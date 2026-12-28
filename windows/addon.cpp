/*
 * Copyright (C) 2026 zelda-oot-longshot contributors
 * SPDX-License-Identifier: MIT
 */

// zelda-oot-oz for Longshot (git.magicbean.dev/MagicBeanDev/Longshot), the
// static recompilation of Ocarina of Time for Switch 2, on Vulkan.
//
// REQUIRED: Longshot's HDR tone mapper on PsychoV35. It allocates the scene
// buffer as RGBA16F (zelda-oot-oz's required allocation change) and its own
// pass keys the scene programs replaced here.
//
// Programs are replaced as Longshot makes their shader modules, not through
// renodx::mods::shader: a replacement at pipeline creation makes ReShade rebuild
// the pipeline through its own API, which keeps no extension structures besides
// dynamic rendering. The driver faulted on those pipelines, and Longshot then
// never builds the programs again (cache/longshot_driver_faults.txt).
// Longshot also makes most compute pipelines from the driver's cache by their
// module identifier, without code: those are made from their code instead, so
// every replacement applies with this session's settings address.
//
// Longshot's pipeline layouts have no room for zelda-oot-oz's descriptor set 1.
// The settings live in a host-visible buffer instead: its device address is
// specialized into every replacement (zelda-oot-oz shared.h,
// RENODX_ZELDA_LONGSHOT) and the buffer is rewritten at every present.
//
// Shaders and settings are zelda-oot-oz's (Carlos Lopez), through its
// RENODX_ZELDA_LONGSHOT path; only the plumbing to Longshot is new.

#define ImTextureID ImU64

#include <deps/imgui/imgui.h>
#include <embed/shaders.h>
#include <include/reshade.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../utils/hash.hpp"
#include "../../utils/minhook.hpp"
#include "../../utils/settings.hpp"
#include "../zelda-oot-oz/shared.h"
#include "./spirv_match_patch.hpp"

// The embedded shaders as (hash, SPIR-V) pairs; renodx::mods::shader is not used.
#define CustomShaderEntry(crc32) {crc32, __##crc32}

namespace {

// The Vulkan ABI the hook uses, as vulkan_core.h declares it for 64-bit
// Windows (RenoDX vendors no Vulkan headers).
struct VkShaderModuleCreateInfo {
  uint32_t s_type;
  const void* next;
  uint32_t flags;
  size_t code_size;
  const uint32_t* code;
};

struct VkBufferDeviceAddressInfo {
  uint32_t s_type;
  const void* next;
  uint64_t buffer;
};

struct VkBaseInStructure {
  uint32_t s_type;
  const VkBaseInStructure* next;
};

struct VkPipelineShaderStageCreateInfo {
  uint32_t s_type;
  const void* next;
  uint32_t flags;
  uint32_t stage;
  uint64_t module;
  const char* name;
  const void* specialization_info;
};

struct VkComputePipelineCreateInfo {
  uint32_t s_type;
  const void* next;
  uint32_t flags;
  VkPipelineShaderStageCreateInfo stage;
  uint64_t layout;
  uint64_t base_pipeline_handle;
  int32_t base_pipeline_index;
};

constexpr uint32_t VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO = 1000244001u;
constexpr uint32_t VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT = 1000462002u;
constexpr uint32_t VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT = 0x00000100u;
constexpr int32_t VK_PIPELINE_COMPILE_REQUIRED = 1000297000;

using PfnVkCreateShaderModule = int32_t (*)(void* device, const VkShaderModuleCreateInfo* create_info,
                                            const void* allocator, void* shader_module);
using PfnVkCreateComputePipelines = int32_t (*)(void* device, uint64_t pipeline_cache, uint32_t create_info_count,
                                                const VkComputePipelineCreateInfo* create_infos, const void* allocator,
                                                uint64_t* pipelines);
using PfnVkGetBufferDeviceAddress = uint64_t (*)(void* device, const VkBufferDeviceAddressInfo* info);
using PfnVkGetDeviceProcAddr = void* (*)(void* device, const char* name);

// shared.h's ZeldaLongshotSettings: what the settings bind and the GPU reads.
struct LongshotSettings {
  ShaderInjectData shader_injection = {};
  float aa_strength = 0.f;
};

struct Replacement {
  std::vector<uint32_t> code;
  std::atomic_flag reported;
};

struct SettingsBuffer {
  reshade::api::device* device = nullptr;
  reshade::api::resource resource = {};
  void* mapped = nullptr;
};

LongshotSettings live_settings = {};
std::atomic_bool hdr_output = false;

// Longshot's Insert menu HDR rows as longshot_options.ini last saved them (hdr: 0 Off, 1 Expanded, 2 Native;
// hdr_tone_mapper: 0 Vanilla, 1 PsychoV35), -1 while unknown. Only Native with PsychoV35 reaches the replacements:
// Expanded and Off draw the game in SDR, and Vanilla keeps the game's scene format, too narrow for zelda-oot-oz.
struct LongshotHdrRows {
  int mode = -1;
  int tone_mapper = -1;
};
std::atomic<LongshotHdrRows> longshot_hdr_rows = {};

// Built at attach; only init_device rewrites the codes, while the hook is off.
std::unordered_map<uint32_t, Replacement> replacements;
SettingsBuffer settings_buffer = {};
std::atomic<uint64_t> settings_address = 0u;
std::mutex dynamic_reported_mutex;
std::unordered_set<uint32_t> dynamic_reported;
PfnVkCreateShaderModule create_shader_module_original = nullptr;
PfnVkCreateComputePipelines create_compute_pipelines_original = nullptr;
// ReShade's vkCreateShaderModule and vkCreateComputePipelines, made at the first init_device.
std::vector<renodx::utils::minhook::Function> hooks;
std::atomic_flag identifiers_reported;

enum class RoleMethod : uint8_t {
  kPending = 0u,
  kExactHash,
  kUniversalMatch,
  kMemoryPatched,
  kSkippedWideGamut,
};

struct RoleStatus {
  RoleMethod method = RoleMethod::kPending;
  uint32_t seen_hash = 0u;
  uint32_t target_hash = 0u;
  uint32_t patched_ops = 0u;
};

std::mutex status_mutex;
std::array<RoleStatus, 8> role_status = {};

void RecordRoleStatus(zelda_longshot_spirv::ShaderRole role, RoleMethod method,
                      uint32_t seen_hash, uint32_t target_hash = 0u, uint32_t patched_ops = 0u) {
  const auto index = static_cast<size_t>(role);
  if (index == 0u || index >= role_status.size()) return;
  const std::scoped_lock lock(status_mutex);
  role_status[index] = {
      .method = method,
      .seen_hash = seen_hash,
      .target_hash = target_hash,
      .patched_ops = patched_ops,
  };
}

// Shader dumping (manual renodx-dump folder, or one-shot renodx-dump-once via the Status UI).
std::filesystem::path exe_dir;
std::filesystem::path dump_folder;
std::mutex dump_mutex;
std::unordered_set<uint32_t> dumped;
std::atomic_bool dump_active = false;
std::atomic_bool dump_one_shot_session = false;
std::atomic_bool dump_armed_next_launch = false;
std::atomic<uint32_t> dumped_count = 0u;

void Dump(uint32_t shader_hash, const VkShaderModuleCreateInfo& create_info) {
  const std::span<const uint32_t> code(create_info.code, create_info.code_size / sizeof(uint32_t));
  size_t at = 5u;
  while (at < code.size() && (code[at] >> 16u) != 0u && (code[at] & 0xFFFFu) != 15u) at += code[at] >> 16u;
  // OpEntryPoint's execution model: 4 Fragment, 5 GLCompute
  if (at + 1u >= code.size() || (code[at + 1u] != 4u && code[at + 1u] != 5u)) return;
  const std::scoped_lock lock(dump_mutex);
  if (dump_folder.empty()) return;
  if (!dumped.insert(shader_hash).second) return;
  std::ofstream out(dump_folder / std::format("0x{:08X}.spv", shader_hash), std::ios::binary);
  if (out) {
    out.write(reinterpret_cast<const char*>(create_info.code), static_cast<std::streamsize>(create_info.code_size));
    if (out) dumped_count.fetch_add(1u, std::memory_order_relaxed);
  }
}

bool ShouldReportDynamic(uint32_t shader_hash) {
  const std::scoped_lock lock(dynamic_reported_mutex);
  return dynamic_reported.insert(shader_hash).second;
}

int32_t CreateShaderModule(void* device, const VkShaderModuleCreateInfo* create_info, const void* allocator,
                           void* shader_module) {
  if (create_info != nullptr && create_info->code != nullptr
      && create_info->code_size >= 20u && (create_info->code_size % sizeof(uint32_t)) == 0u) {
    const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(
        reinterpret_cast<const uint8_t*>(create_info->code), create_info->code_size);
    const std::span<const uint32_t> code_span(create_info->code, create_info->code_size / sizeof(uint32_t));

    // Fast path: known CRC32 key embedded in this add-on.
    auto pair = replacements.find(shader_hash);
    if (pair != replacements.end()) {
      if (!pair->second.reported.test_and_set()) {
        reshade::log::message(reshade::log::level::info,
                              std::format("zelda-oot-longshot: replaced 0x{:08X}", shader_hash).c_str());
      }
      RecordRoleStatus(zelda_longshot_spirv::RoleForKnownHash(shader_hash), RoleMethod::kExactHash,
                       shader_hash, shader_hash);
      const auto& replacement = pair->second;
      VkShaderModuleCreateInfo replaced_info = *create_info;
      replaced_info.code = replacement.code.data();
      replaced_info.code_size = replacement.code.size() * sizeof(uint32_t);
      return create_shader_module_original(device, &replaced_info, allocator, shader_module);
    }

    // Universal fallback: match by SPIR-V signature and either reuse an embedded
    // replacement, patch aa_prepare / reconstruction in memory, or leave native
    // wide-gamut passes untouched.
    const auto match = zelda_longshot_spirv::AnalyzeAndMatch(code_span);
    if (match.kind == zelda_longshot_spirv::MatchKind::kAlreadyWideGamut) {
      if (ShouldReportDynamic(shader_hash)) {
        reshade::log::message(reshade::log::level::info,
                              std::format("zelda-oot-longshot: skipped 0x{:08X} ({})",
                                          shader_hash, match.label)
                                  .c_str());
      }
      RecordRoleStatus(match.role, RoleMethod::kSkippedWideGamut, shader_hash);
      return create_shader_module_original(device, create_info, allocator, shader_module);
    }
    if (match.kind == zelda_longshot_spirv::MatchKind::kStaticReplacement) {
      if (const auto target = replacements.find(match.replacement_key); target != replacements.end()) {
        if (ShouldReportDynamic(shader_hash)) {
          reshade::log::message(reshade::log::level::info,
                                std::format("zelda-oot-longshot: replaced 0x{:08X} as 0x{:08X} ({})",
                                            shader_hash, match.replacement_key, match.label)
                                    .c_str());
        }
        RecordRoleStatus(match.role, RoleMethod::kUniversalMatch, shader_hash, match.replacement_key);
        const auto& replacement = target->second;
        VkShaderModuleCreateInfo replaced_info = *create_info;
        replaced_info.code = replacement.code.data();
        replaced_info.code_size = replacement.code.size() * sizeof(uint32_t);
        return create_shader_module_original(device, &replaced_info, allocator, shader_module);
      }
    } else if (match.kind == zelda_longshot_spirv::MatchKind::kPatchTo2020
               || match.kind == zelda_longshot_spirv::MatchKind::kPatchTo709) {
      const uint64_t addr = settings_address.load(std::memory_order_acquire);
      if (addr != 0u) {
        const bool to_2020 = (match.kind == zelda_longshot_spirv::MatchKind::kPatchTo2020);
        uint32_t converted = 0u;
        const std::vector<uint32_t> patched =
            zelda_longshot_spirv::PatchSpirvInMemory(code_span, to_2020, addr, &converted);
        if (!patched.empty()) {
          if (ShouldReportDynamic(shader_hash)) {
            reshade::log::message(reshade::log::level::info,
                                  std::format("zelda-oot-longshot: patched 0x{:08X} in memory ({}, {} {})",
                                              shader_hash, match.label, converted,
                                              to_2020 ? "fetches" : "stores")
                                      .c_str());
          }
          RecordRoleStatus(match.role, RoleMethod::kMemoryPatched, shader_hash, 0u, converted);
          VkShaderModuleCreateInfo replaced_info = *create_info;
          replaced_info.code = patched.data();
          replaced_info.code_size = patched.size() * sizeof(uint32_t);
          return create_shader_module_original(device, &replaced_info, allocator, shader_module);
        }
        if (ShouldReportDynamic(shader_hash)) {
          reshade::log::message(reshade::log::level::warning,
                                std::format("zelda-oot-longshot: failed to patch 0x{:08X} in memory ({}); leaving original",
                                            shader_hash, match.label)
                                    .c_str());
        }
      }
    }

    if (dump_active.load(std::memory_order_relaxed)) Dump(shader_hash, *create_info);
  }
  return create_shader_module_original(device, create_info, allocator, shader_module);
}

// Longshot recreates most compute pipelines from the driver's cache by their
// shader module identifier, with no code, so CreateShaderModule never sees
// them: the pipeline would be the original program, or a replacement holding
// an earlier session's settings address. They are answered as not cached, and
// Longshot then makes them from their code, as on any cache miss
// (vk_draw.cpp compute_pipeline_by_module_id; RX_VK_MODULE_IDS=0 alike).
int32_t CreateComputePipelines(void* device, uint64_t pipeline_cache, uint32_t create_info_count,
                               const VkComputePipelineCreateInfo* create_infos, const void* allocator,
                               uint64_t* pipelines) {
  const std::span<const VkComputePipelineCreateInfo> infos(create_infos, create_info_count);
  const bool all_by_identifier = !infos.empty() && std::ranges::all_of(infos, [](const auto& info) {
    if ((info.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) == 0u || info.stage.module != 0u) {
      return false;
    }
    for (auto* next = static_cast<const VkBaseInStructure*>(info.stage.next); next != nullptr; next = next->next) {
      if (next->s_type == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT) return true;
    }
    return false;
  });
  if (!all_by_identifier) {
    return create_compute_pipelines_original(device, pipeline_cache, create_info_count, create_infos, allocator, pipelines);
  }
  if (!identifiers_reported.test_and_set()) {
    reshade::log::message(reshade::log::level::info,
                          "zelda-oot-longshot: compute pipelines asked by module identifier are made from their code");
  }
  std::fill_n(pipelines, create_info_count, 0u);
  return VK_PIPELINE_COMPILE_REQUIRED;
}

bool IsPsychoVEnabled() {
  return live_settings.shader_injection.tone_map_type == RENODX_TONE_MAP_TYPE_PSYCHOV35;
}

bool IsCustomToneMapperEnabled() {
  return live_settings.shader_injection.tone_map_type != RENODX_TONE_MAP_TYPE_VANILLA;
}

bool IsHdrOutputEnabled() {
  return hdr_output && IsCustomToneMapperEnabled();
}

bool DrawStatusPanel() {
  constexpr ImVec4 kGreen(0.35f, 0.90f, 0.45f, 1.f);
  constexpr ImVec4 kAmber(1.00f, 0.78f, 0.25f, 1.f);
  constexpr ImVec4 kRed(1.00f, 0.40f, 0.40f, 1.f);
  constexpr ImVec4 kGray(0.65f, 0.65f, 0.65f, 1.f);

  std::array<RoleStatus, 8> snapshot = {};
  {
    const std::scoped_lock lock(status_mutex);
    snapshot = role_status;
  }

  const bool is_hdr = hdr_output.load(std::memory_order_relaxed);
  const uint64_t addr = settings_address.load(std::memory_order_acquire);
  const auto rows = longshot_hdr_rows.load(std::memory_order_relaxed);

  ImGui::TextColored(is_hdr ? kGreen : kAmber, "%s",
                     is_hdr ? "Output: HDR10 / scRGB active" : "Output: SDR (HDR inactive)");
  if (addr != 0u) {
    ImGui::TextColored(kGreen, "%s", std::format("Settings buffer: active (0x{:X})", addr).c_str());
  } else {
    ImGui::TextColored(kRed, "%s", "Settings buffer: inactive");
  }
  if (rows.mode == 2 && rows.tone_mapper == 1) {
    ImGui::TextColored(kGreen, "%s", "Longshot HDR: Native + PsychoV35");
  } else if (rows.mode == -1 && rows.tone_mapper == -1) {
    ImGui::TextColored(kGray, "%s", "Longshot HDR: reading config...");
  } else {
    ImGui::TextColored(kAmber, "%s",
                       std::format("Longshot HDR: mode={}, tone_mapper={} (need 2 / 1)",
                                   rows.mode, rows.tone_mapper)
                           .c_str());
  }

  const auto& aa = snapshot[static_cast<size_t>(zelda_longshot_spirv::ShaderRole::kAa)];
  const auto& dlss = snapshot[static_cast<size_t>(zelda_longshot_spirv::ShaderRole::kDlssOutput)];
  const auto& recon = snapshot[static_cast<size_t>(zelda_longshot_spirv::ShaderRole::kReconstruction)];
  const bool aa_ok = aa.method != RoleMethod::kPending;
  const bool out_up_replaced = dlss.method == RoleMethod::kExactHash
                               || dlss.method == RoleMethod::kUniversalMatch
                               || recon.method == RoleMethod::kExactHash
                               || recon.method == RoleMethod::kMemoryPatched;
  if (out_up_replaced && !aa_ok) {
    ImGui::TextColored(kRed, "%s",
                       "WARNING: Upscaler/Reconstruction replaced without AA — possible BT.2020 color mismatch!");
  }

  ImGui::Separator();

  struct RowDesc {
    zelda_longshot_spirv::ShaderRole role;
    const char* name;
    bool optional_idle;
  };
  constexpr std::array<RowDesc, 7> kRows = {{
      {zelda_longshot_spirv::ShaderRole::kOutput, "HDR10 Output", false},
      {zelda_longshot_spirv::ShaderRole::kScene, "Scene (PsychoV35)", false},
      {zelda_longshot_spirv::ShaderRole::kSceneLocalExposure, "Local Exposure", true},
      {zelda_longshot_spirv::ShaderRole::kAa, "AA", false},
      {zelda_longshot_spirv::ShaderRole::kAaPrepare, "AA Prepare", false},
      {zelda_longshot_spirv::ShaderRole::kDlssOutput, "Upscaler Output", false},
      {zelda_longshot_spirv::ShaderRole::kReconstruction, "Reconstruction", true},
  }};
  for (const auto& row : kRows) {
    const auto& st = snapshot[static_cast<size_t>(row.role)];
    switch (st.method) {
      case RoleMethod::kExactHash:
        ImGui::TextColored(kGreen, "%s", std::format("{}: exact 0x{:08X}", row.name, st.seen_hash).c_str());
        break;
      case RoleMethod::kUniversalMatch:
        ImGui::TextColored(kGreen, "%s",
                           std::format("{}: universal 0x{:08X} -> 0x{:08X}",
                                       row.name, st.seen_hash, st.target_hash)
                               .c_str());
        break;
      case RoleMethod::kMemoryPatched:
        ImGui::TextColored(kGreen, "%s",
                           std::format("{}: patched 0x{:08X} ({} ops)",
                                       row.name, st.seen_hash, st.patched_ops)
                               .c_str());
        break;
      case RoleMethod::kSkippedWideGamut:
        ImGui::TextColored(kAmber, "%s",
                           std::format("{}: native wide-gamut 0x{:08X} (skipped)",
                                       row.name, st.seen_hash)
                               .c_str());
        break;
      case RoleMethod::kPending:
      default:
        ImGui::TextColored(kGray, "%s",
                           std::format("{}: {}", row.name, row.optional_idle ? "idle" : "waiting...").c_str());
        break;
    }
  }

  ImGui::Separator();

  const bool is_dumping = dump_active.load(std::memory_order_relaxed);
  const bool is_armed = dump_armed_next_launch.load(std::memory_order_relaxed);
  const uint32_t count = dumped_count.load(std::memory_order_relaxed);
  if (is_dumping) {
    std::string folder_name;
    {
      const std::scoped_lock lock(dump_mutex);
      folder_name = dump_folder.filename().string();
    }
    ImGui::TextColored(kAmber, "%s",
                       std::format("Shader dump: ON ({} files -> {})",
                                   count, folder_name.empty() ? "renodx-dump" : folder_name)
                           .c_str());
    if (ImGui::Button("Stop dump")) {
      dump_active.store(false, std::memory_order_relaxed);
    }
  } else if (is_armed) {
    ImGui::TextColored(kAmber, "%s", "Shader dump armed for next launch (1x, auto-off)");
    if (ImGui::Button("Cancel")) {
      const std::scoped_lock lock(dump_mutex);
      if (!exe_dir.empty()) {
        std::error_code ec;
        std::filesystem::remove(exe_dir / "renodx-dump-once.flag", ec);
      }
      dump_armed_next_launch.store(false, std::memory_order_relaxed);
    }
  } else {
    ImGui::TextColored(kGray, "%s", "Shader dump: Off");
    if (ImGui::Button("Arm dump next launch (1x)")) {
      const std::scoped_lock lock(dump_mutex);
      if (!exe_dir.empty()) {
        std::ofstream flag(exe_dir / "renodx-dump-once.flag", std::ios::binary | std::ios::trunc);
        if (flag) {
          flag << "1\n";
          flag.flush();
          if (flag) dump_armed_next_launch.store(true, std::memory_order_relaxed);
        }
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Dump now")) {
      const std::scoped_lock lock(dump_mutex);
      if (!exe_dir.empty()) {
        std::error_code ec;
        const auto folder = exe_dir / "renodx-dump-once";
        std::filesystem::create_directories(folder, ec);
        if (!ec || std::filesystem::is_directory(folder, ec)) {
          dump_folder = folder;
          dump_one_shot_session.store(true, std::memory_order_relaxed);
          dump_active.store(true, std::memory_order_relaxed);
        }
      }
    }
  }

  return false;
}

// zelda-oot-oz's settings, less what Longshot's programs cannot take: eye
// adaptation (no state images without set 1) and the reconstruction modes
// (Longshot's own network runs; its stores return to BT.709 as Native does).
renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "Longshot's HDR is not on Native: set Insert menu > Display > HDR (Graphics > HDR on older Longshot) to Native (the game's). "
                 "RenoDX replaces the game's own HDR programs, which Expanded and Off never run.",
        .section = "Output",
        .tint = 0xFF6B6B,
        .is_visible = [] {
          const auto rows = longshot_hdr_rows.load();
          return rows.mode != -1 && rows.mode != 2;
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "Longshot's HDR tone mapper is not PsychoV35: set Insert menu > Display > HDR > HDR tone mapper (Graphics > HDR on older Longshot) to PsychoV35. "
                 "It only gives RenoDX the scene buffer it needs; the look is chosen here, with Tone Mapper.",
        .section = "Output",
        .tint = 0xFF6B6B,
        .is_visible = [] {
          const auto rows = longshot_hdr_rows.load();
          return rows.mode == 2 && rows.tone_mapper != -1 && rows.tone_mapper != 1;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapPeakNits",
        .binding = &live_settings.shader_injection.peak_white_nits,
        .default_value = 1000.f,
        .can_reset = false,
        .label = "Peak Brightness",
        .section = "Output",
        .min = 48.f,
        .max = 4000.f,
        .is_enabled = &IsHdrOutputEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapGameNits",
        .binding = &live_settings.shader_injection.diffuse_white_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = "Output",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = &IsHdrOutputEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapUINits",
        .binding = &live_settings.shader_injection.graphics_white_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = "Output",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = &IsHdrOutputEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "GlobalColorSpace",
        .binding = &live_settings.shader_injection.custom_flags,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .packed_values = {0u, 4u, 8u},
        .label = "Global Color Space",
        .section = "Output",
        .labels = {"Vanilla", "BT709", "DCI-P3"},
        .is_enabled = []() { return hdr_output.load(); },
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapTypeV3",
        .binding = &live_settings.shader_injection.tone_map_type,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Tonemapper",
        .section = "Grading",
        .labels = {"Vanilla", "PsychoV35"},
        .parse = [](float value) {
          if (value == 1.f) return RENODX_TONE_MAP_TYPE_PSYCHOV35;
          return RENODX_TONE_MAP_TYPE_VANILLA;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "MidgrayMatching",
        .binding = &live_settings.shader_injection.custom_flags,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .packed_values = {0u, 1u},
        .label = "Midgray",
        .section = "Grading",
        .labels = {"Render", "Vanilla"},
        .is_enabled = &IsPsychoVEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "VanillaSlope",
        .binding = &live_settings.shader_injection.custom_flags,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .packed_values = {0u, 2u},
        .label = "Match Tone Slope",
        .section = "Grading",
        .labels = {"Off", "On"},
        .is_enabled = &IsPsychoVEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeConeContrast",
        .binding = &live_settings.shader_injection.tone_map_cone_contrast,
        .default_value = 50.f,
        .label = "Tone Slope",
        .section = "Grading",
        .max = 100.f,
        .is_enabled = &IsPsychoVEnabled,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxGameHueClip",
        .binding = &live_settings.shader_injection.custom_hue_clip,
        .default_value = 50.f,
        .label = "Hue Clip Emulation",
        .section = "Grading",
        .min = 0.f,
        .max = 100.f,
        .format = "%.0f",
        .is_enabled = &IsPsychoVEnabled,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeExposure",
        .binding = &live_settings.shader_injection.tone_map_exposure,
        .default_value = 1.f,
        .label = "Exposure",
        .section = "Grading",
        .min = 0.f,
        .max = 2.f,
        .format = "%.2fx",
        .is_enabled = &IsCustomToneMapperEnabled,
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlights",
        .binding = &live_settings.shader_injection.tone_map_highlights,
        .default_value = 50.f,
        .label = "Highlights",
        .section = "Grading",
        .max = 100.f,
        .is_enabled = &IsCustomToneMapperEnabled,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeShadows",
        .binding = &live_settings.shader_injection.tone_map_shadows,
        .default_value = 50.f,
        .label = "Shadows",
        .section = "Grading",
        .max = 100.f,
        .is_enabled = &IsCustomToneMapperEnabled,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeContrast",
        .binding = &live_settings.shader_injection.tone_map_contrast,
        .default_value = 50.f,
        .label = "Contrast",
        .section = "Grading",
        .max = 100.f,
        .is_enabled = &IsCustomToneMapperEnabled,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeSaturation",
        .binding = &live_settings.shader_injection.tone_map_saturation,
        .default_value = 50.f,
        .label = "Saturation",
        .section = "Grading",
        .max = 100.f,
        .is_enabled = &IsCustomToneMapperEnabled,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxLocalExposure",
        .binding = &live_settings.shader_injection.local_exposure,
        .default_value = 0.f,
        .label = "Local Exposure",
        .section = "Effects",
        .min = 0.f,
        .max = 100.f,
        .is_enabled = []() { return !IsCustomToneMapperEnabled(); },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloom",
        .binding = &live_settings.shader_injection.bloom_strength,
        .default_value = 50.f,
        .label = "Bloom",
        .section = "Effects",
        .min = 0.f,
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DebugAAStrength",
        .binding = &live_settings.aa_strength,
        // zelda-oot-oz defaults to 100; its author recommends 0.
        .default_value = 0.f,
        .label = "AA Strength",
        .section = "Effects",
        .min = 0.f,
        .max = 100.f,
        .format = "%.0f",
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Reset All",
        .section = "Options",
        .on_change = []() { renodx::utils::settings::ResetSettings(); },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .label = "Live Status",
        .section = "Status",
        .on_draw = &DrawStatusPanel,
    },
};

void OnPresetOff() {
  renodx::utils::settings::UpdateSettings({
      {"ToneMapTypeV3", 0.f},
      {"ColorGradeExposure", 1.f},
      {"ToneMapPeakNits", 1000.f},
      {"ToneMapGameNits", 203.f},
      {"ToneMapUINits", 203.f},
      {"ColorGradeHighlights", 50.f},
      {"ColorGradeShadows", 50.f},
      {"ColorGradeContrast", 50.f},
      {"ColorGradeSaturation", 50.f},
      {"ColorGradeConeContrast", 50.f},
      {"GlobalColorSpace", 0.f},
      {"FxGameHueClip", 0.f},
      {"MidgrayMatching", 1.f},
      {"VanillaSlope", 1.f},
      {"FxLocalExposure", 50.f},
      {"FxBloom", 50.f},
      {"DebugAAStrength", 100.f},
  });
}

void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::vulkan || settings_buffer.device != nullptr) return;

  auto* native_device = reinterpret_cast<void*>(device->get_native());
  // ReShade's layer answers vkCreateShaderModule with its own hook for any device.
  const auto get_device_proc_addr = reinterpret_cast<PfnVkGetDeviceProcAddr>(
      GetProcAddress(reshade::internal::get_reshade_module_handle(), "vkGetDeviceProcAddr"));
  if (get_device_proc_addr == nullptr) {
    reshade::log::message(reshade::log::level::error, "zelda-oot-longshot: ReShade's vkGetDeviceProcAddr not found");
    return;
  }
  const auto get_buffer_device_address = reinterpret_cast<PfnVkGetBufferDeviceAddress>(
      get_device_proc_addr(native_device, "vkGetBufferDeviceAddress"));
  const auto create_shader_module = reinterpret_cast<PfnVkCreateShaderModule>(
      get_device_proc_addr(native_device, "vkCreateShaderModule"));
  const auto create_compute_pipelines = reinterpret_cast<PfnVkCreateComputePipelines>(
      get_device_proc_addr(native_device, "vkCreateComputePipelines"));
  if (get_buffer_device_address == nullptr || create_shader_module == nullptr || create_compute_pipelines == nullptr) {
    reshade::log::message(reshade::log::level::error, "zelda-oot-longshot: device functions not found");
    return;
  }

  // ReShade's allocator gives buffers read by non-pixel shaders
  // VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT (and device-address memory).
  reshade::api::resource resource = {};
  if (!device->create_resource(
          reshade::api::resource_desc(sizeof(LongshotSettings), reshade::api::memory_heap::cpu_to_gpu,
                                      reshade::api::resource_usage::shader_resource_non_pixel),
          nullptr, reshade::api::resource_usage::shader_resource_non_pixel, &resource)) {
    reshade::log::message(reshade::log::level::error, "zelda-oot-longshot: settings buffer not created; nothing replaced");
    return;
  }
  void* mapped = nullptr;
  const VkBufferDeviceAddressInfo address_info = {
      .s_type = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
      .next = nullptr,
      .buffer = resource.handle,
  };
  const uint64_t address = get_buffer_device_address(native_device, &address_info);
  if (address == 0u
      || !device->map_buffer_region(resource, 0u, sizeof(LongshotSettings), reshade::api::map_access::write_only, &mapped)) {
    device->destroy_resource(resource);
    reshade::log::message(reshade::log::level::error, "zelda-oot-longshot: settings buffer has no address; nothing replaced");
    return;
  }
  std::memcpy(mapped, &live_settings, sizeof(live_settings));
  settings_buffer = {.device = device, .resource = resource, .mapped = mapped};

  // The address into each replacement's specialization constants 112 and 113.
  for (auto& [hash, replacement] : replacements) {
    std::unordered_map<uint32_t, uint32_t> spec_id_of_result;
    std::span<uint32_t> code = replacement.code;
    for (size_t at = 5u; at < code.size() && (code[at] >> 16u) != 0u; at += code[at] >> 16u) {
      const bool is_spec_id_decoration = (code[at] & 0xFFFFu) == 71u && (code[at] >> 16u) >= 4u && code[at + 2u] == 1u;
      if (is_spec_id_decoration) {
        spec_id_of_result[code[at + 1u]] = code[at + 3u];
      }
    }
    for (size_t at = 5u; at < code.size() && (code[at] >> 16u) != 0u; at += code[at] >> 16u) {
      const bool is_32_bit_spec_constant = (code[at] & 0xFFFFu) == 50u && (code[at] >> 16u) == 4u;
      if (!is_32_bit_spec_constant) continue;
      if (auto spec_id = spec_id_of_result.find(code[at + 2u]); spec_id != spec_id_of_result.end()) {
        if (spec_id->second == 112u) {
          code[at + 3u] = static_cast<uint32_t>(address);
        } else if (spec_id->second == 113u) {
          code[at + 3u] = static_cast<uint32_t>(address >> 32u);
        }
      }
    }
  }

  settings_address.store(address, std::memory_order_release);

  wchar_t executable_path[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, executable_path, MAX_PATH);
  {
    const std::scoped_lock lock(dump_mutex);
    std::error_code ec;
    exe_dir = std::filesystem::path(executable_path).parent_path();
    dump_folder.clear();
    dumped.clear();
    dumped_count.store(0u, std::memory_order_relaxed);
    dump_active.store(false, std::memory_order_relaxed);
    dump_one_shot_session.store(false, std::memory_order_relaxed);
    dump_armed_next_launch.store(false, std::memory_order_relaxed);

    const auto marker = exe_dir / "renodx-dump-once.flag";
    const auto manual_folder = exe_dir / "renodx-dump";
    if (std::filesystem::exists(marker, ec)) {
      std::filesystem::remove(marker, ec);
      const auto once_folder = exe_dir / "renodx-dump-once";
      std::error_code dir_ec;
      std::filesystem::create_directories(once_folder, dir_ec);
      if (!dir_ec || std::filesystem::is_directory(once_folder, dir_ec)) {
        dump_folder = once_folder;
        dump_active.store(true, std::memory_order_relaxed);
        dump_one_shot_session.store(true, std::memory_order_relaxed);
        reshade::log::message(
            reshade::log::level::info,
            ("zelda-oot-longshot: one-shot shader dump active -> " + once_folder.string()
             + " (auto-disarmed for next launch)")
                .c_str());
      } else {
        reshade::log::message(
            reshade::log::level::warning,
            ("zelda-oot-longshot: could not create one-shot dump folder " + once_folder.string()).c_str());
      }
    } else if (std::filesystem::is_directory(manual_folder, ec)) {
      dump_folder = manual_folder;
      dump_active.store(true, std::memory_order_relaxed);
      reshade::log::message(reshade::log::level::info,
                            ("zelda-oot-longshot: unreplaced programs written to " + manual_folder.string()).c_str());
    }
  }

  if (hooks.empty()) {
    hooks = {
        {create_shader_module, &CreateShaderModule, &create_shader_module_original},
        {create_compute_pipelines, &CreateComputePipelines, &create_compute_pipelines_original},
    };
    renodx::utils::minhook::Initialize();
    std::ranges::for_each(hooks, renodx::utils::minhook::Create);
  }
  std::ranges::for_each(hooks, renodx::utils::minhook::Enable);
  reshade::log::message(
      reshade::log::level::info,
      std::format("zelda-oot-longshot: {} programs (+ universal SPIR-V fallback), settings at 0x{:X}",
                  replacements.size(), address)
          .c_str());
}

void OnDestroyDevice(reshade::api::device* device) {
  if (device != settings_buffer.device) return;
  // Programs made after this would read a freed address.
  std::ranges::for_each(hooks, renodx::utils::minhook::Disable);
  settings_address.store(0u, std::memory_order_release);
  {
    const std::scoped_lock lock(dynamic_reported_mutex);
    dynamic_reported.clear();
  }
  {
    const std::scoped_lock lock(status_mutex);
    role_status = {};
  }
  {
    const std::scoped_lock lock(dump_mutex);
    dump_active.store(false, std::memory_order_relaxed);
    dump_one_shot_session.store(false, std::memory_order_relaxed);
    dumped_count.store(0u, std::memory_order_relaxed);
    dumped.clear();
    dump_folder.clear();
  }
  device->unmap_buffer_region(settings_buffer.resource);
  device->destroy_resource(settings_buffer.resource);
  settings_buffer = {};
}

void OnPresent([[maybe_unused]] reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
               [[maybe_unused]] const reshade::api::rect* source_rect, [[maybe_unused]] const reshade::api::rect* dest_rect,
               [[maybe_unused]] uint32_t dirty_rect_count, [[maybe_unused]] const reshade::api::rect* dirty_rects) {
  const auto color_space = swapchain->get_color_space();
  hdr_output = color_space == reshade::api::color_space::hdr10_st2084
               || color_space == reshade::api::color_space::extended_srgb_linear;
  if (settings_buffer.mapped != nullptr) {
    std::memcpy(settings_buffer.mapped, &live_settings, sizeof(live_settings));
  }
  // Longshot keeps its HDR rows in the profile its launcher names in LONGSHOT_PROFILE from v4.0, in
  // settings/settings.toml (table ["system/hdr"]: hdr = "native-the-game-s", hdr_tone_mapper = "psychov35"), and before
  // in longshot_options.ini in the game folder, the parent of the executable's bin.
  static auto hdr_rows_read_at = std::chrono::steady_clock::time_point{};
  if (const auto now = std::chrono::steady_clock::now(); now - hdr_rows_read_at >= std::chrono::seconds(2)) {
    hdr_rows_read_at = now;
    LongshotHdrRows rows = {};
    wchar_t profile_path[MAX_PATH] = {};
    if (const DWORD profile_length = GetEnvironmentVariableW(L"LONGSHOT_PROFILE", profile_path, MAX_PATH);
        profile_length > 0 && profile_length < MAX_PATH) {
      std::ifstream settings_file(std::filesystem::path(profile_path) / "settings" / "settings.toml");
      bool in_hdr_table = false;
      for (std::string line; std::getline(settings_file, line);) {
        if (line.starts_with("[")) {
          in_hdr_table = line.starts_with("[\"system/hdr\"]");
        } else if (in_hdr_table && line.starts_with("hdr = ")) {
          if (line.find("native") != std::string::npos) {
            rows.mode = 2;
          } else if (line.find("expanded") != std::string::npos) {
            rows.mode = 1;
          } else {
            rows.mode = 0;
          }
        } else if (in_hdr_table && line.starts_with("hdr_tone_mapper = ")) {
          rows.tone_mapper = (line.find("psychov35") != std::string::npos ? 1 : 0);
        }
      }
    } else {
      wchar_t executable_path[MAX_PATH] = {};
      GetModuleFileNameW(nullptr, executable_path, MAX_PATH);
      std::ifstream options(std::filesystem::path(executable_path).parent_path().parent_path() / "longshot_options.ini");
      for (std::string line; std::getline(options, line);) {
        if (line.starts_with("hdr=")) {
          rows.mode = std::atoi(line.c_str() + 4);
        } else if (line.starts_with("hdr_tone_mapper=")) {
          rows.tone_mapper = std::atoi(line.c_str() + 16);
        }
      }
    }
    if (const auto last = longshot_hdr_rows.exchange(rows); last.mode != rows.mode || last.tone_mapper != rows.tone_mapper) {
      reshade::log::message(reshade::log::level::info,
                            std::format("zelda-oot-longshot: Longshot HDR {} (2 Native), tone mapper {} (1 PsychoV35)",
                                        rows.mode, rows.tone_mapper)
                                .c_str());
    }
  }
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION =
    "RenoDX for The Legend of Zelda: Ocarina of Time for Switch 2 (Longshot)";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD reason, [[maybe_unused]] LPVOID reserved) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;
      for (const auto& [hash, code] : std::initializer_list<std::pair<uint32_t, std::span<const uint8_t>>>{
               __CUSTOM_SHADER_ENTRIES}) {
        auto& replacement = replacements[hash];
        replacement.code.resize(code.size() / sizeof(uint32_t));
        std::memcpy(replacement.code.data(), code.data(), code.size());
      }
      renodx::utils::settings::Use(reason, &settings, &OnPresetOff);
      reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::present>(OnPresent);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
      renodx::utils::settings::Use(reason, &settings, &OnPresetOff);
      if (!hooks.empty()) {
        renodx::utils::minhook::Uninitialize();
        hooks.clear();
      }
      reshade::unregister_addon(h_module);
      break;
  }
  return TRUE;
}
