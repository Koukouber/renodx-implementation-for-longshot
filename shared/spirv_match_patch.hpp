/*
 * Copyright (C) 2026 zelda-oot-longshot contributors
 * SPDX-License-Identifier: MIT
 */

// Universal SPIR-V signature matcher and in-memory binary patcher for Longshot.
//
// Keeps zelda-oot-longshot working across Longshot updates and GPU vendors
// when exact CRC32 shader keys change:
//   - Known static replacements (scene mappers, HDR10 PQ encoder, AA, DLSS
//     RGBA16F output) are recognized by their SPIR-V interface and constants.
//   - Longshot's own AA edge analysis (aa_prepare) and reconstruction network
//     are patched directly in memory (BT.709 <-> BT.2020 when the tonemapper
//     is not Vanilla, reading live settings via PhysicalStorageBuffer64 and
//     specialization constants 112/113), matching patch_spirv.py.

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zelda_longshot_spirv {

enum class ShaderRole : uint8_t {
  kNone = 0u,
  kOutput,
  kScene,
  kSceneLocalExposure,
  kAa,
  kAaPrepare,
  kDlssOutput,
  kReconstruction,
};

enum class MatchKind {
  kNone,
  kStaticReplacement,
  kPatchTo2020,
  kPatchTo709,
  kAlreadyWideGamut,
};

struct MatchResult {
  MatchKind kind = MatchKind::kNone;
  ShaderRole role = ShaderRole::kNone;
  uint32_t replacement_key = 0u;
  const char* label = "";
};

inline ShaderRole RoleForKnownHash(uint32_t hash) {
  switch (hash) {
    case 0xC749AC23u:
    case 0x0B2E4ECAu:
      return ShaderRole::kOutput;
    case 0x7530EC65u:
    case 0x2C0CE1BCu:
    case 0x5A27CED7u:
    case 0x065310CCu:
      return ShaderRole::kScene;
    case 0xA3BF5F5Eu:
    case 0xF73D6753u:
    case 0x126F5FFDu:
      return ShaderRole::kSceneLocalExposure;
    case 0xFDEDE835u:
    case 0xC5A85B16u:
    case 0x64877C29u:
    case 0xFEC58AD8u:
      return ShaderRole::kAa;
    case 0x526B5218u:
    case 0xE8AF6429u:
    case 0xBE01CFA3u:
    case 0xE94C255Du:
    case 0x3E76BC08u:
    case 0xEE3F4FFAu:
      return ShaderRole::kAaPrepare;
    case 0xF844378Fu:
      return ShaderRole::kDlssOutput;
    case 0xB3A6267Cu:
    case 0xCE4D0E1Cu:
    case 0x6B7DE483u:
      return ShaderRole::kReconstruction;
    default:
      return ShaderRole::kNone;
  }
}

namespace detail {

constexpr uint32_t kSpirvMagic = 0x07230203u;

// Opcodes
constexpr uint32_t kOpExtension = 10u;
constexpr uint32_t kOpExtInstImport = 11u;
constexpr uint32_t kOpExtInst = 12u;
constexpr uint32_t kOpMemoryModel = 14u;
constexpr uint32_t kOpEntryPoint = 15u;
constexpr uint32_t kOpExecutionMode = 16u;
constexpr uint32_t kOpCapability = 17u;
constexpr uint32_t kOpTypeVoid = 19u;
constexpr uint32_t kOpTypeBool = 20u;
constexpr uint32_t kOpTypeInt = 21u;
constexpr uint32_t kOpTypeFloat = 22u;
constexpr uint32_t kOpTypeVector = 23u;
constexpr uint32_t kOpTypeImage = 25u;
constexpr uint32_t kOpTypeSampledImage = 27u;
constexpr uint32_t kOpTypeStruct = 30u;
constexpr uint32_t kOpTypePointer = 32u;
constexpr uint32_t kOpConstant = 43u;
constexpr uint32_t kOpConstantComposite = 44u;
constexpr uint32_t kOpSpecConstantTrue = 48u;
constexpr uint32_t kOpSpecConstantFalse = 49u;
constexpr uint32_t kOpSpecConstant = 50u;
constexpr uint32_t kOpFunction = 54u;
constexpr uint32_t kOpVariable = 59u;
constexpr uint32_t kOpLoad = 61u;
constexpr uint32_t kOpDecorate = 71u;
constexpr uint32_t kOpVectorShuffle = 79u;
constexpr uint32_t kOpCompositeConstruct = 80u;
constexpr uint32_t kOpCompositeExtract = 81u;
constexpr uint32_t kOpImageSampleImplicitLod = 87u;
constexpr uint32_t kOpImageSampleExplicitLod = 88u;
constexpr uint32_t kOpImageFetch = 95u;
constexpr uint32_t kOpImageRead = 98u;
constexpr uint32_t kOpImageWrite = 99u;
constexpr uint32_t kOpImageQuerySizeLod = 103u;
constexpr uint32_t kOpUConvert = 113u;
constexpr uint32_t kOpConvertUToPtr = 120u;
constexpr uint32_t kOpDot = 148u;
constexpr uint32_t kOpSelect = 169u;
constexpr uint32_t kOpFOrdEqual = 180u;
constexpr uint32_t kOpShiftLeftLogical = 196u;
constexpr uint32_t kOpBitwiseOr = 197u;
constexpr uint32_t kOpBitFieldUExtract = 203u;

// Constants / enums
constexpr uint32_t kExecModelFragment = 4u;
constexpr uint32_t kExecModelGLCompute = 5u;
constexpr uint32_t kExecModeLocalSize = 17u;
constexpr uint32_t kCapInt64 = 11u;
constexpr uint32_t kCapPhysicalStorageBufferAddresses = 5347u;
constexpr uint32_t kCapCooperativeMatrixKHR = 6022u;
constexpr uint32_t kAddressingLogical = 0u;
constexpr uint32_t kAddressingPhysicalStorageBuffer64 = 5348u;
constexpr uint32_t kDecoSpecId = 1u;
constexpr uint32_t kDecoBinding = 33u;
constexpr uint32_t kStorageUniformConstant = 0u;
constexpr uint32_t kStorageUniform = 2u;
constexpr uint32_t kStoragePushConstant = 9u;
constexpr uint32_t kStorageStorageBuffer = 12u;
constexpr uint32_t kStoragePhysicalStorageBuffer = 5349u;
constexpr uint32_t kDim2D = 1u;
constexpr uint32_t kDim3D = 2u;
constexpr uint32_t kImageFormatRgba16f = 2u;
constexpr uint32_t kMemOperandAligned = 2u;
constexpr uint32_t kGlslStd450Sqrt = 31u;

inline uint32_t MakeHeader(uint32_t word_count, uint32_t opcode) {
  return (word_count << 16u) | (opcode & 0xFFFFu);
}

inline bool LiteralStringEquals(std::span<const uint32_t> words, std::string_view expected) {
  if (words.empty()) return false;
  const auto bytes = std::as_bytes(words);
  size_t len = 0u;
  while (len < bytes.size() && bytes[len] != std::byte{0}) ++len;
  if (len != expected.size()) return false;
  return std::memcmp(bytes.data(), expected.data(), len) == 0;
}

inline void AppendLiteralString(std::vector<uint32_t>& inst, std::string_view str) {
  const size_t word_count = (str.size() + 1u + 3u) / 4u;
  const size_t base = inst.size();
  inst.resize(base + word_count, 0u);
  std::memcpy(inst.data() + base, str.data(), str.size());
}

inline void SortUnique(std::vector<uint32_t>& v) {
  std::ranges::sort(v);
  const auto [first, last] = std::ranges::unique(v);
  v.erase(first, last);
}

inline bool IsHeaderOrMetaOpcode(uint32_t op) {
  switch (op) {
    case 2u:     // OpSourceContinued
    case 3u:     // OpSource
    case 4u:     // OpSourceExtension
    case 5u:     // OpName
    case 6u:     // OpMemberName
    case 7u:     // OpString
    case 10u:    // OpExtension
    case 11u:    // OpExtInstImport
    case 14u:    // OpMemoryModel
    case 15u:    // OpEntryPoint
    case 16u:    // OpExecutionMode
    case 17u:    // OpCapability
    case 71u:    // OpDecorate
    case 72u:    // OpMemberDecorate
    case 73u:    // OpDecorationGroup
    case 74u:    // OpGroupDecorate
    case 75u:    // OpGroupMemberDecorate
    case 330u:   // OpModuleProcessed
    case 331u:   // OpExecutionModeId
    case 332u:   // OpDecorateId
    case 5632u:  // OpDecorateString
    case 5633u:  // OpMemberDecorateString
      return true;
    default:
      return false;
  }
}

// Opcodes whose word[1] is a result type and word[2] is a value result ID.
inline bool ProducesValueResult(uint32_t op) {
  if (IsHeaderOrMetaOpcode(op)) return false;
  switch (op) {
    case 19u:   // OpTypeVoid
    case 20u:   // OpTypeBool
    case 21u:   // OpTypeInt
    case 22u:   // OpTypeFloat
    case 23u:   // OpTypeVector
    case 24u:   // OpTypeMatrix
    case 25u:   // OpTypeImage
    case 26u:   // OpTypeSampler
    case 27u:   // OpTypeSampledImage
    case 28u:   // OpTypeArray
    case 29u:   // OpTypeRuntimeArray
    case 30u:   // OpTypeStruct
    case 31u:   // OpTypeOpaque
    case 32u:   // OpTypePointer
    case 33u:   // OpTypeFunction
    case 34u:   // OpTypeEvent
    case 35u:   // OpTypeDeviceEvent
    case 36u:   // OpTypeReserveId
    case 37u:   // OpTypeQueue
    case 38u:   // OpTypePipe
    case 39u:   // OpTypeForwardPointer
    case 56u:   // OpFunctionEnd
    case 62u:   // OpStore
    case 63u:   // OpCopyMemory
    case 64u:   // OpCopyMemorySized
    case 99u:   // OpImageWrite
    case 218u:  // OpEmitVertex
    case 219u:  // OpEndPrimitive
    case 224u:  // OpControlBarrier
    case 225u:  // OpMemoryBarrier
    case 246u:  // OpLoopMerge
    case 247u:  // OpSelectionMerge
    case 248u:  // OpLabel
    case 249u:  // OpBranch
    case 250u:  // OpBranchConditional
    case 251u:  // OpSwitch
    case 252u:  // OpKill
    case 253u:  // OpReturn
    case 254u:  // OpReturnValue
    case 255u:  // OpUnreachable
    case 256u:  // OpLifetimeStart
    case 257u:  // OpLifetimeStop
    case 263u:  // OpGroupWaitEvents
    case 8u:    // OpLine
    case 317u:  // OpNoLine
    case 4416u: // OpTerminateInvocation
    case 5364u: // OpDemoteToHelperInvocation
      return false;
    default:
      return true;
  }
}

struct ImageTypeInfo {
  uint32_t sampled_type = 0u;
  uint32_t dim = 0u;
  uint32_t sampled = 0u;
  uint32_t format = 0u;
};

struct PtrTypeInfo {
  uint32_t storage_class = 0u;
  uint32_t pointee = 0u;
};

struct VarInfo {
  uint32_t id = 0u;
  uint32_t ptr_type = 0u;
  uint32_t storage_class = 0u;
};

struct StorageImageBinding {
  uint32_t binding = 0u;
  uint32_t format = 0u;
};

inline bool HasBinding(const std::unordered_map<uint32_t, uint32_t>& binding_of_id, uint32_t id, uint32_t& out) {
  if (const auto it = binding_of_id.find(id); it != binding_of_id.end()) {
    out = it->second;
    return true;
  }
  return false;
}

inline std::array<std::array<float, 3>, 3> ComputeColorMatrix(bool to_2020) {
  constexpr std::array<std::array<double, 3>, 3> kBt709ToXyz = {{
      {0.4123907993, 0.3575843394, 0.1804807884},
      {0.2126390059, 0.7151686788, 0.0721923154},
      {0.0193308187, 0.1191947798, 0.9505321522},
  }};
  constexpr std::array<std::array<double, 3>, 3> kXyzToBt709 = {{
      {3.2409699419, -1.5373831776, -0.4986107603},
      {-0.9692436363, 1.8759675015, 0.0415550574},
      {0.0556300797, -0.2039769589, 1.0569715142},
  }};
  constexpr std::array<std::array<double, 3>, 3> kBt2020ToXyz = {{
      {0.6369580483, 0.1446169036, 0.1688809752},
      {0.2627002120, 0.6779980715, 0.0593017165},
      {0.0000000000, 0.0280726930, 1.0609850577},
  }};
  constexpr std::array<std::array<double, 3>, 3> kXyzToBt2020 = {{
      {1.7166511880, -0.3556707838, -0.2533662814},
      {-0.6666843518, 1.6164812366, 0.0157685458},
      {0.0176398574, -0.0427706133, 0.9421031212},
  }};
  const auto& a = to_2020 ? kXyzToBt2020 : kXyzToBt709;
  const auto& b = to_2020 ? kBt709ToXyz : kBt2020ToXyz;
  std::array<std::array<float, 3>, 3> m = {};
  for (size_t r = 0u; r < 3u; ++r) {
    for (size_t c = 0u; c < 3u; ++c) {
      double sum = 0.0;
      for (size_t k = 0u; k < 3u; ++k) sum += a[r][k] * b[k][c];
      m[r][c] = static_cast<float>(sum);
    }
  }
  return m;
}

}  // namespace detail

inline MatchResult AnalyzeAndMatch(std::span<const uint32_t> code) {
  using namespace detail;
  if (code.size() < 5u || code[0] != kSpirvMagic) return {};

  uint32_t exec_model = 0u;
  bool has_entry_point = false;
  std::array<uint32_t, 3> local_size = {0u, 0u, 0u};
  bool has_local_size = false;
  bool has_coopmat = false;
  uint32_t glsl_std_450_id = 0u;

  std::unordered_map<uint32_t, uint32_t> spec_id_of_id;
  std::unordered_map<uint32_t, uint32_t> binding_of_id;
  std::vector<uint32_t> spec_bool_ids;

  uint32_t f32_type = 0u;
  uint32_t u32_type = 0u;
  uint32_t s32_type = 0u;
  std::vector<std::pair<uint32_t, std::pair<uint32_t, uint32_t>>> vector_types;  // (id, (comp, count))
  std::unordered_map<uint32_t, std::vector<uint32_t>> struct_members;
  std::unordered_map<uint32_t, ImageTypeInfo> img_types;
  std::unordered_map<uint32_t, uint32_t> sampled_img_types;
  std::unordered_map<uint32_t, PtrTypeInfo> ptr_types;
  std::vector<VarInfo> global_vars;

  // Constant bits collected in a single pass, checked against f32_type after parsing.
  std::vector<std::pair<uint32_t, uint32_t>> scalar_constants;  // (type_id, bits)

  // Raw instruction stats that depend on resolved type IDs.
  std::vector<std::pair<uint32_t, uint32_t>> candidate_results;  // (type_id, result_id)
  std::vector<uint32_t> fetch_result_types;
  std::vector<uint32_t> image_write_texel_ids;
  uint32_t fetches_total = 0u;
  uint32_t samples_implicit = 0u;
  uint32_t samples_explicit = 0u;
  uint32_t writes_total = 0u;
  uint32_t image_reads = 0u;
  uint32_t query_size_lod = 0u;
  uint32_t sqrts = 0u;
  bool has_bitfield_uextract = false;

  bool in_function = false;
  for (size_t at = 5u; at < code.size();) {
    const uint32_t word0 = code[at];
    const uint32_t wc = word0 >> 16u;
    const uint32_t op = word0 & 0xFFFFu;
    if (wc == 0u || at + wc > code.size()) return {};

    if (op == kOpFunction) {
      in_function = true;
    } else if (op == kOpCapability && wc >= 2u) {
      if (code[at + 1u] == kCapCooperativeMatrixKHR) has_coopmat = true;
    } else if (op == kOpExtInstImport && wc >= 3u) {
      if (LiteralStringEquals(code.subspan(at + 2u, wc - 2u), "GLSL.std.450")) {
        glsl_std_450_id = code[at + 1u];
      }
    } else if (op == kOpEntryPoint && wc >= 4u) {
      exec_model = code[at + 1u];
      has_entry_point = true;
      if (exec_model != kExecModelFragment && exec_model != kExecModelGLCompute) return {};
    } else if (op == kOpExecutionMode && wc >= 6u && code[at + 2u] == kExecModeLocalSize) {
      local_size = {code[at + 3u], code[at + 4u], code[at + 5u]};
      has_local_size = true;
    } else if (op == kOpDecorate && wc >= 4u) {
      if (code[at + 2u] == kDecoSpecId) {
        spec_id_of_id[code[at + 1u]] = code[at + 3u];
      } else if (code[at + 2u] == kDecoBinding) {
        binding_of_id[code[at + 1u]] = code[at + 3u];
      }
    } else if (op == kOpTypeInt && wc == 4u && code[at + 2u] == 32u) {
      if (code[at + 3u] == 0u) u32_type = code[at + 1u];
      else if (code[at + 3u] == 1u) s32_type = code[at + 1u];
    } else if (op == kOpTypeFloat && wc == 3u && code[at + 2u] == 32u) {
      f32_type = code[at + 1u];
    } else if (op == kOpTypeVector && wc == 4u) {
      vector_types.push_back({code[at + 1u], {code[at + 2u], code[at + 3u]}});
    } else if (op == kOpTypeStruct && wc >= 2u) {
      auto& members = struct_members[code[at + 1u]];
      members.assign(code.begin() + static_cast<std::ptrdiff_t>(at + 2u),
                     code.begin() + static_cast<std::ptrdiff_t>(at + wc));
    } else if (op == kOpTypeImage && wc >= 9u) {
      img_types[code[at + 1u]] = {code[at + 2u], code[at + 3u], code[at + 7u], code[at + 8u]};
    } else if (op == kOpTypeSampledImage && wc == 3u) {
      sampled_img_types[code[at + 1u]] = code[at + 2u];
    } else if (op == kOpTypePointer && wc == 4u) {
      ptr_types[code[at + 1u]] = {code[at + 2u], code[at + 3u]};
    } else if ((op == kOpSpecConstantTrue || op == kOpSpecConstantFalse) && wc == 3u) {
      spec_bool_ids.push_back(code[at + 2u]);
    } else if (op == kOpConstant && wc == 4u) {
      scalar_constants.push_back({code[at + 1u], code[at + 3u]});
    } else if (op == kOpVariable && wc >= 4u && !in_function) {
      global_vars.push_back({code[at + 2u], code[at + 1u], code[at + 3u]});
    }

    if (wc >= 3u && ProducesValueResult(op)) {
      candidate_results.push_back({code[at + 1u], code[at + 2u]});
    }

    if (in_function) {
      if (op == kOpImageFetch && wc >= 5u) {
        ++fetches_total;
        fetch_result_types.push_back(code[at + 1u]);
      } else if (op == kOpImageSampleImplicitLod && wc >= 5u) {
        ++samples_implicit;
      } else if (op == kOpImageSampleExplicitLod && wc >= 6u) {
        ++samples_explicit;
      } else if (op == kOpImageWrite && wc >= 4u) {
        ++writes_total;
        image_write_texel_ids.push_back(code[at + 3u]);
      } else if (op == kOpImageRead && wc >= 5u) {
        ++image_reads;
      } else if (op == kOpImageQuerySizeLod && wc >= 5u) {
        ++query_size_lod;
      } else if (op == kOpExtInst && wc >= 5u && glsl_std_450_id != 0u
                 && code[at + 3u] == glsl_std_450_id && code[at + 4u] == kGlslStd450Sqrt) {
        ++sqrts;
      } else if (op == kOpBitFieldUExtract && wc >= 6u) {
        has_bitfield_uextract = true;
      }
    }

    at += wc;
  }

  if (!has_entry_point || f32_type == 0u) return {};

  // Never match modules that already carry Longshot RenoDX specialization IDs.
  for (const auto& [id, sid] : spec_id_of_id) {
    if (sid == 112u || sid == 113u) return {};
  }

  bool has_spec_id_0_bool = false;
  for (uint32_t id : spec_bool_ids) {
    if (const auto it = spec_id_of_id.find(id); it != spec_id_of_id.end() && it->second == 0u) {
      has_spec_id_0_bool = true;
      break;
    }
  }

  uint32_t v4_f32_type = 0u;
  uint32_t v2_s32_type = 0u;
  for (const auto& [id, info] : vector_types) {
    if (info.first == f32_type && info.second == 4u) v4_f32_type = id;
    else if (s32_type != 0u && info.first == s32_type && info.second == 2u) v2_s32_type = id;
  }

  std::unordered_set<uint32_t> v4_values;
  uint32_t fetches_v4 = 0u;
  uint32_t writes_v4 = 0u;
  if (v4_f32_type != 0u) {
    for (const auto& [type_id, res_id] : candidate_results) {
      if (type_id == v4_f32_type) v4_values.insert(res_id);
    }
    for (uint32_t t : fetch_result_types) {
      if (t == v4_f32_type) ++fetches_v4;
    }
    for (uint32_t texel_id : image_write_texel_ids) {
      if (v4_values.contains(texel_id)) ++writes_v4;
    }
  }

  // Exact f32 constant checks + approximate ITU-R BT.709 <-> BT.2020 matrix detection
  // (guards against double-converting if a future Longshot build adds native wide gamut).
  bool has_c_slope = false;
  bool has_c_cone = false;
  bool has_c_pq_m1 = false;
  bool has_c_pq_m2 = false;
  bool has_c_pq_c1 = false;
  bool has_c_pq_c2 = false;
  bool has_c_pq_c3 = false;
  bool has_c_1e4 = false;
  bool has_c_1e5 = false;
  bool has_c_0_5 = false;
  bool has_c_8_0 = false;

  bool m709_2020_00 = false;
  bool m709_2020_01 = false;
  bool m709_2020_11 = false;
  bool m709_2020_22 = false;
  bool m2020_709_00 = false;
  bool m2020_709_01 = false;
  bool m2020_709_11 = false;
  bool m2020_709_22 = false;

  auto approx_eq = [](float value, float target) { return std::fabs(value - target) < 2e-3f; };

  for (const auto& [type_id, bits] : scalar_constants) {
    if (type_id != f32_type) continue;
    has_c_slope |= bits == std::bit_cast<uint32_t>(1.3355037565264822f);
    has_c_cone |= bits == std::bit_cast<uint32_t>(1.51324785f);
    has_c_pq_m1 |= bits == std::bit_cast<uint32_t>(0.1593017578125f);
    has_c_pq_m2 |= bits == std::bit_cast<uint32_t>(78.84375f);
    has_c_pq_c1 |= bits == std::bit_cast<uint32_t>(0.8359375f);
    has_c_pq_c2 |= bits == std::bit_cast<uint32_t>(18.8515625f);
    has_c_pq_c3 |= bits == std::bit_cast<uint32_t>(18.6875f);
    has_c_1e4 |= bits == std::bit_cast<uint32_t>(9.9999997473787516355514526367188e-05f);
    has_c_1e5 |= bits == std::bit_cast<uint32_t>(9.9999997473787516355514526367188e-06f);
    has_c_0_5 |= bits == std::bit_cast<uint32_t>(0.5f);
    has_c_8_0 |= bits == std::bit_cast<uint32_t>(8.0f);

    const float val = std::bit_cast<float>(bits);
    m709_2020_00 |= approx_eq(val, 0.627404f);
    m709_2020_01 |= approx_eq(val, 0.329283f);
    m709_2020_11 |= approx_eq(val, 0.919540f);
    m709_2020_22 |= approx_eq(val, 0.895595f);
    m2020_709_00 |= approx_eq(val, 1.660491f);
    m2020_709_01 |= approx_eq(val, -0.587641f);
    m2020_709_11 |= approx_eq(val, 1.132900f);
    m2020_709_22 |= approx_eq(val, 1.118730f);
  }

  const bool has_bt709_to_bt2020 = m709_2020_00 && m709_2020_01 && m709_2020_11 && m709_2020_22;
  const bool has_bt2020_to_bt709 = m2020_709_00 && m2020_709_01 && m2020_709_11 && m2020_709_22;
  const bool has_wide_gamut_matrix = has_bt709_to_bt2020 || has_bt2020_to_bt709;

  // Resolve global variable interfaces and bindings.
  bool has_push_constant = false;
  size_t push_constant_member_count = 0u;
  bool push_constant_first_is_v2_s32 = false;
  bool has_image_3d = false;
  uint32_t other_image_vars = 0u;

  std::vector<uint32_t> ubo_bindings;
  std::vector<uint32_t> ssbo_bindings;
  std::vector<uint32_t> sampler2d_f32_bindings;
  std::vector<uint32_t> sampler3d_bindings;
  std::vector<StorageImageBinding> storage2d_f32_bindings;
  std::vector<StorageImageBinding> storage2d_u32_bindings;
  std::vector<uint32_t> unique_bindings;

  for (const auto& var : global_vars) {
    const auto pit = ptr_types.find(var.ptr_type);
    const uint32_t pointee = (pit != ptr_types.end()) ? pit->second.pointee : 0u;

    uint32_t binding = 0u;
    const bool has_b = HasBinding(binding_of_id, var.id, binding);

    if (var.storage_class == kStoragePushConstant) {
      has_push_constant = true;
      if (const auto sit = struct_members.find(pointee); sit != struct_members.end()) {
        push_constant_member_count = sit->second.size();
        if (!sit->second.empty() && v2_s32_type != 0u) {
          push_constant_first_is_v2_s32 = (sit->second[0] == v2_s32_type);
        }
      }
    } else if (var.storage_class == kStorageUniform) {
      if (has_b) {
        ubo_bindings.push_back(binding);
        unique_bindings.push_back(binding);
      }
    } else if (var.storage_class == kStorageStorageBuffer) {
      if (has_b) {
        ssbo_bindings.push_back(binding);
        unique_bindings.push_back(binding);
      }
    } else if (var.storage_class == kStorageUniformConstant) {
      if (has_b) unique_bindings.push_back(binding);
      if (const auto sit = sampled_img_types.find(pointee); sit != sampled_img_types.end()) {
        if (const auto iit = img_types.find(sit->second); iit != img_types.end()) {
          const auto& info = iit->second;
          if (info.dim == kDim2D && info.sampled_type == f32_type) {
            if (has_b) sampler2d_f32_bindings.push_back(binding);
          } else if (info.dim == kDim3D) {
            has_image_3d = true;
            if (has_b) sampler3d_bindings.push_back(binding);
          } else {
            ++other_image_vars;
          }
        } else {
          ++other_image_vars;
        }
      } else if (const auto iit = img_types.find(pointee); iit != img_types.end() && iit->second.sampled == 2u) {
        const auto& info = iit->second;
        if (info.dim == kDim2D && info.sampled_type == f32_type) {
          if (has_b) storage2d_f32_bindings.push_back({binding, info.format});
        } else if (info.dim == kDim2D && u32_type != 0u && info.sampled_type == u32_type) {
          if (has_b) storage2d_u32_bindings.push_back({binding, info.format});
        } else {
          if (info.dim == kDim3D) has_image_3d = true;
          ++other_image_vars;
        }
      } else {
        ++other_image_vars;
      }
    }
  }

  SortUnique(ubo_bindings);
  SortUnique(ssbo_bindings);
  SortUnique(sampler2d_f32_bindings);
  SortUnique(sampler3d_bindings);
  SortUnique(unique_bindings);

  if (exec_model == kExecModelFragment) {
    // 1. PsychoV35 scene mapper (without local exposure grid).
    if (has_c_slope && has_c_cone && !has_image_3d
        && unique_bindings == std::vector<uint32_t>{1u, 2u, 3u}
        && ubo_bindings == std::vector<uint32_t>{1u}
        && sampler2d_f32_bindings == std::vector<uint32_t>{2u, 3u}
        && other_image_vars == 0u) {
      return {MatchKind::kStaticReplacement, ShaderRole::kScene, 0x5A27CED7u, "Longshot's PsychoV35 scene"};
    }
    // 2. PsychoV35 gameplay scene mapper (with 3D local exposure grid).
    if (has_c_slope && has_c_cone && has_image_3d
        && unique_bindings == std::vector<uint32_t>{1u, 2u, 3u, 4u, 5u}
        && ubo_bindings == std::vector<uint32_t>{1u, 2u}
        && sampler2d_f32_bindings == std::vector<uint32_t>{3u, 4u}
        && sampler3d_bindings == std::vector<uint32_t>{5u}
        && other_image_vars == 0u) {
      return {MatchKind::kStaticReplacement, ShaderRole::kSceneLocalExposure, 0x126F5FFDu,
              "Longshot's PsychoV35 scene"};
    }
    // 3. Native HDR10 PQ output encoder.
    if (has_c_pq_m1 && has_c_pq_m2 && has_c_pq_c1 && has_c_pq_c2 && has_c_pq_c3 && has_c_1e4
        && !has_image_3d
        && unique_bindings == std::vector<uint32_t>{1u, 2u}
        && ubo_bindings == std::vector<uint32_t>{1u}
        && sampler2d_f32_bindings == std::vector<uint32_t>{2u}
        && other_image_vars == 0u) {
      return {MatchKind::kStaticReplacement, ShaderRole::kOutput, 0x0B2E4ECAu, "Longshot's HDR10 output encoder"};
    }
    return {};
  }

  if (!has_local_size) return {};

  // 4. Game AA pass (128x1x1).
  if (local_size == std::array<uint32_t, 3>{128u, 1u, 1u}
      && !has_coopmat && !has_push_constant
      && ubo_bindings == std::vector<uint32_t>{0u}
      && sampler2d_f32_bindings == std::vector<uint32_t>{1u, 2u}
      && storage2d_f32_bindings.size() == 1u && storage2d_f32_bindings[0].binding == 3u
      && storage2d_u32_bindings.empty() && other_image_vars == 0u
      && fetches_v4 == 4u && samples_explicit == 4u && writes_total == 2u
      && sqrts == 6u && image_reads == 0u
      && has_c_1e5 && has_c_0_5 && has_c_8_0 && has_bitfield_uextract) {
    if (has_wide_gamut_matrix) {
      return {MatchKind::kAlreadyWideGamut, ShaderRole::kAa, 0u, "Longshot's AA (already BT.709/BT.2020)"};
    }
    return {MatchKind::kStaticReplacement, ShaderRole::kAa, 0xFEC58AD8u, "Longshot's AA"};
  }

  // 5. Longshot DLSS RGBA16F output (dlss_out.comp -DDLSS_RGBA16F).
  if (local_size == std::array<uint32_t, 3>{8u, 8u, 1u}
      && has_push_constant && push_constant_member_count == 1u && push_constant_first_is_v2_s32
      && has_spec_id_0_bool
      && unique_bindings == std::vector<uint32_t>{0u, 1u}
      && sampler2d_f32_bindings == std::vector<uint32_t>{0u}
      && storage2d_f32_bindings.size() == 1u
      && storage2d_f32_bindings[0].binding == 1u
      && storage2d_f32_bindings[0].format == kImageFormatRgba16f
      && storage2d_u32_bindings.empty() && other_image_vars == 0u
      && fetches_total == 1u && samples_explicit == 1u && writes_total == 1u && query_size_lod == 1u) {
    if (has_wide_gamut_matrix) {
      return {MatchKind::kAlreadyWideGamut, ShaderRole::kDlssOutput, 0u,
              "Longshot's DLSS RGBA16F output (already BT.709/BT.2020)"};
    }
    return {MatchKind::kStaticReplacement, ShaderRole::kDlssOutput, 0xF844378Fu, "Longshot's DLSS RGBA16F output"};
  }

  // 6. AA edge analysis (aa_prepare, 192x1x1) -> patch RGBA OpImageFetch BT.709 -> BT.2020.
  if (local_size == std::array<uint32_t, 3>{192u, 1u, 1u}
      && !has_coopmat
      && ubo_bindings.size() == 1u
      && ssbo_bindings.size() >= 2u && ssbo_bindings.size() <= 3u
      && sampler2d_f32_bindings.size() == 1u
      && storage2d_u32_bindings.size() == 1u
      && storage2d_f32_bindings.empty() && other_image_vars == 0u
      && fetches_v4 == 5u && fetches_total == 5u && writes_total == 1u
      && samples_explicit == 0u && samples_implicit == 0u && sqrts == 15u) {
    if (has_wide_gamut_matrix) {
      return {MatchKind::kAlreadyWideGamut, ShaderRole::kAaPrepare, 0u,
              "Longshot's AA edge analysis (already BT.709/BT.2020)"};
    }
    return {MatchKind::kPatchTo2020, ShaderRole::kAaPrepare, 0u, "Longshot's AA edge analysis -> BT.2020"};
  }

  // 7. Reconstruction network (128x1x1) -> patch OpImageWrite BT.2020 -> signed BT.709.
  if (local_size == std::array<uint32_t, 3>{128u, 1u, 1u}
      && ubo_bindings.size() == 1u
      && ssbo_bindings.size() >= 1u && ssbo_bindings.size() <= 2u
      && sampler2d_f32_bindings.size() == 1u
      && storage2d_f32_bindings.size() == 1u
      && storage2d_u32_bindings.empty() && other_image_vars == 0u
      && fetches_total == 0u && samples_explicit == 18u
      && writes_v4 == 18u && writes_total == 18u && image_reads == 0u) {
    if (has_wide_gamut_matrix) {
      return {MatchKind::kAlreadyWideGamut, ShaderRole::kReconstruction, 0u,
              "Longshot's reconstruction (already BT.709/BT.2020)"};
    }
    return {MatchKind::kPatchTo709, ShaderRole::kReconstruction, 0u, "Longshot's reconstruction -> BT.709"};
  }

  return {};
}

// Rewrites raw Longshot SPIR-V in memory, matching patch_spirv.py:
//   - to_2020 == true: every vec4 OpImageFetch converts BT.709 -> BT.2020.
//   - to_2020 == false: every OpImageWrite texel converts BT.2020 -> signed BT.709.
// Conversion runs only when the first float at settings_address (tone_map_type) != 0.
inline std::vector<uint32_t> PatchSpirvInMemory(std::span<const uint32_t> code, bool to_2020,
                                                uint64_t settings_address, uint32_t* converted_out = nullptr) {
  using namespace detail;
  if (converted_out != nullptr) *converted_out = 0u;
  if (code.size() < 5u || code[0] != kSpirvMagic || settings_address == 0u) return {};

  const uint32_t spirv_version = code[1];
  uint32_t next_id = code[3];
  bool has_cap_psb = false;
  bool has_cap_int64 = false;
  bool has_ext_psb = false;

  uint32_t f32 = 0u;
  uint32_t u32 = 0u;
  uint32_t u64 = 0u;
  uint32_t bool_t = 0u;
  std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> vec_types;  // (id, comp, count)

  size_t first_non_cap = code.size();
  size_t first_global = code.size();
  size_t first_func = code.size();

  for (size_t at = 5u; at < code.size();) {
    const uint32_t word0 = code[at];
    const uint32_t wc = word0 >> 16u;
    const uint32_t op = word0 & 0xFFFFu;
    if (wc == 0u || at + wc > code.size()) return {};

    if (first_non_cap == code.size() && op != kOpCapability) first_non_cap = at;
    if (first_global == code.size() && !IsHeaderOrMetaOpcode(op)) first_global = at;
    if (first_func == code.size() && op == kOpFunction) first_func = at;

    if (op == kOpCapability && wc >= 2u) {
      if (code[at + 1u] == kCapPhysicalStorageBufferAddresses) has_cap_psb = true;
      else if (code[at + 1u] == kCapInt64) has_cap_int64 = true;
    } else if (op == kOpExtension && wc >= 2u) {
      if (LiteralStringEquals(code.subspan(at + 1u, wc - 1u), "SPV_KHR_physical_storage_buffer")) {
        has_ext_psb = true;
      }
    } else if (op == kOpTypeBool && wc == 2u) {
      bool_t = code[at + 1u];
    } else if (op == kOpTypeFloat && wc == 3u && code[at + 2u] == 32u) {
      f32 = code[at + 1u];
    } else if (op == kOpTypeInt && wc == 4u && code[at + 3u] == 0u) {
      if (code[at + 2u] == 32u) u32 = code[at + 1u];
      else if (code[at + 2u] == 64u) u64 = code[at + 1u];
    } else if (op == kOpTypeVector && wc == 4u) {
      vec_types.emplace_back(code[at + 1u], code[at + 2u], code[at + 3u]);
    }

    // Defensive bound update on known result-defining instructions.
    if (wc >= 2u && (op == kOpTypeVoid || op == kOpTypeBool || op == kOpTypeInt || op == kOpTypeFloat
                     || op == kOpTypeVector || op == kOpTypeImage || op == kOpTypeSampledImage
                     || op == kOpTypeStruct || op == kOpTypePointer)) {
      next_id = std::max(next_id, code[at + 1u] + 1u);
    } else if (wc >= 3u && ProducesValueResult(op)) {
      next_id = std::max(next_id, code[at + 2u] + 1u);
    }

    at += wc;
  }

  uint32_t v3 = 0u;
  uint32_t v4 = 0u;
  for (const auto& [id, comp, count] : vec_types) {
    if (comp == f32 && count == 3u) v3 = id;
    else if (comp == f32 && count == 4u) v4 = id;
  }

  if (f32 == 0u || v4 == 0u || first_global >= first_func || first_func >= code.size()) return {};

  auto fresh = [&next_id]() { return next_id++; };

  std::vector<uint32_t> new_globals;
  auto emit_inst = [](std::vector<uint32_t>& dst, uint32_t op, std::initializer_list<uint32_t> operands) {
    dst.push_back(MakeHeader(static_cast<uint32_t>(operands.size() + 1u), op));
    dst.insert(dst.end(), operands.begin(), operands.end());
  };

  if (v3 == 0u) {
    v3 = fresh();
    emit_inst(new_globals, kOpTypeVector, {v3, f32, 3u});
  }
  if (u32 == 0u) {
    u32 = fresh();
    emit_inst(new_globals, kOpTypeInt, {u32, 32u, 0u});
  }
  if (u64 == 0u) {
    u64 = fresh();
    emit_inst(new_globals, kOpTypeInt, {u64, 64u, 0u});
  }
  if (bool_t == 0u) {
    bool_t = fresh();
    emit_inst(new_globals, kOpTypeBool, {bool_t});
  }

  const uint32_t float_ptr = fresh();
  emit_inst(new_globals, kOpTypePointer, {float_ptr, kStoragePhysicalStorageBuffer, f32});

  const auto matrix = ComputeColorMatrix(to_2020);
  std::array<uint32_t, 3> rows = {};
  for (size_t r = 0u; r < 3u; ++r) {
    std::array<uint32_t, 3> comps = {};
    for (size_t c = 0u; c < 3u; ++c) {
      comps[c] = fresh();
      emit_inst(new_globals, kOpConstant, {f32, comps[c], std::bit_cast<uint32_t>(matrix[r][c])});
    }
    rows[r] = fresh();
    emit_inst(new_globals, kOpConstantComposite, {v3, rows[r], comps[0], comps[1], comps[2]});
  }

  const uint32_t shift_id = fresh();
  const uint32_t zero_id = fresh();
  const uint32_t addr_lo_id = fresh();
  const uint32_t addr_hi_id = fresh();
  emit_inst(new_globals, kOpConstant, {u64, shift_id, 32u, 0u});
  emit_inst(new_globals, kOpConstant, {f32, zero_id, 0u});
  emit_inst(new_globals, kOpSpecConstant, {u32, addr_lo_id, static_cast<uint32_t>(settings_address)});
  emit_inst(new_globals, kOpSpecConstant, {u32, addr_hi_id, static_cast<uint32_t>(settings_address >> 32u)});

  std::vector<uint32_t> out;
  out.reserve(code.size() + code.size() / 8u + 128u);
  out.insert(out.end(), code.begin(), code.begin() + 5);

  auto emit_convert = [&](uint32_t raw_val_id, uint32_t out_val_id) {
    const uint32_t rgb = fresh();
    const uint32_t d0 = fresh();
    const uint32_t d1 = fresh();
    const uint32_t d2 = fresh();
    const uint32_t alpha = fresh();
    const uint32_t converted = fresh();
    const uint32_t lo64 = fresh();
    const uint32_t hi64 = fresh();
    const uint32_t high_part = fresh();
    const uint32_t addr = fresh();
    const uint32_t ptr = fresh();
    const uint32_t tonemapper = fresh();
    const uint32_t vanilla = fresh();

    emit_inst(out, kOpVectorShuffle, {v3, rgb, raw_val_id, raw_val_id, 0u, 1u, 2u});
    emit_inst(out, kOpDot, {f32, d0, rows[0], rgb});
    emit_inst(out, kOpDot, {f32, d1, rows[1], rgb});
    emit_inst(out, kOpDot, {f32, d2, rows[2], rgb});
    emit_inst(out, kOpCompositeExtract, {f32, alpha, raw_val_id, 3u});
    emit_inst(out, kOpCompositeConstruct, {v4, converted, d0, d1, d2, alpha});
    emit_inst(out, kOpUConvert, {u64, lo64, addr_lo_id});
    emit_inst(out, kOpUConvert, {u64, hi64, addr_hi_id});
    emit_inst(out, kOpShiftLeftLogical, {u64, high_part, hi64, shift_id});
    emit_inst(out, kOpBitwiseOr, {u64, addr, high_part, lo64});
    emit_inst(out, kOpConvertUToPtr, {float_ptr, ptr, addr});
    emit_inst(out, kOpLoad, {f32, tonemapper, ptr, kMemOperandAligned, 4u});
    emit_inst(out, kOpFOrdEqual, {bool_t, vanilla, tonemapper, zero_id});
    emit_inst(out, kOpSelect, {v4, out_val_id, vanilla, raw_val_id, converted});
  };

  uint32_t converted = 0u;
  const bool need_psb_ext = (spirv_version < 0x00010500u) && !has_ext_psb;

  for (size_t at = 5u; at < code.size();) {
    if (at == 5u) {
      if (!has_cap_psb) emit_inst(out, kOpCapability, {kCapPhysicalStorageBufferAddresses});
      if (!has_cap_int64) emit_inst(out, kOpCapability, {kCapInt64});
    }
    if (at == first_non_cap && need_psb_ext) {
      std::vector<uint32_t> ext_inst;
      ext_inst.push_back(0u);
      AppendLiteralString(ext_inst, "SPV_KHR_physical_storage_buffer");
      ext_inst[0] = MakeHeader(static_cast<uint32_t>(ext_inst.size()), kOpExtension);
      out.insert(out.end(), ext_inst.begin(), ext_inst.end());
    }
    if (at == first_global) {
      emit_inst(out, kOpDecorate, {addr_lo_id, kDecoSpecId, 112u});
      emit_inst(out, kOpDecorate, {addr_hi_id, kDecoSpecId, 113u});
    }
    if (at == first_func) {
      out.insert(out.end(), new_globals.begin(), new_globals.end());
    }

    const uint32_t word0 = code[at];
    const uint32_t wc = word0 >> 16u;
    const uint32_t op = word0 & 0xFFFFu;

    if (op == kOpMemoryModel && wc == 3u && code[at + 1u] == kAddressingLogical) {
      emit_inst(out, kOpMemoryModel, {kAddressingPhysicalStorageBuffer64, code[at + 2u]});
      at += wc;
      continue;
    }

    if (at >= first_func) {
      if (to_2020 && op == kOpImageFetch && wc >= 5u && code[at + 1u] == v4) {
        const uint32_t orig_id = code[at + 2u];
        const uint32_t raw_id = fresh();
        out.push_back(word0);
        out.push_back(code[at + 1u]);
        out.push_back(raw_id);
        out.insert(out.end(), code.begin() + static_cast<std::ptrdiff_t>(at + 3u),
                   code.begin() + static_cast<std::ptrdiff_t>(at + wc));
        emit_convert(raw_id, orig_id);
        ++converted;
        at += wc;
        continue;
      }
      if (!to_2020 && op == kOpImageWrite && wc >= 4u) {
        const uint32_t texel_id = code[at + 3u];
        const uint32_t chosen_id = fresh();
        emit_convert(texel_id, chosen_id);
        out.push_back(word0);
        out.push_back(code[at + 1u]);
        out.push_back(code[at + 2u]);
        out.push_back(chosen_id);
        out.insert(out.end(), code.begin() + static_cast<std::ptrdiff_t>(at + 4u),
                   code.begin() + static_cast<std::ptrdiff_t>(at + wc));
        ++converted;
        at += wc;
        continue;
      }
    }

    out.insert(out.end(), code.begin() + static_cast<std::ptrdiff_t>(at),
               code.begin() + static_cast<std::ptrdiff_t>(at + wc));
    at += wc;
  }

  if (converted == 0u) return {};
  out[3] = next_id;
  if (converted_out != nullptr) *converted_out = converted;
  return out;
}

}  // namespace zelda_longshot_spirv
