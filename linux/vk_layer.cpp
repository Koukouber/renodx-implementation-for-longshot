/*
 * Copyright (C) 2026 zelda-oot-longshot contributors
 * SPDX-License-Identifier: MIT
 *
 * Native Linux x86-64 Vulkan implicit layer for zelda-oot-oz on Longshot.
 * Feature parity with the Windows ReShade universal v2 add-on:
 *   - 23 embedded exact CRC32 shader replacements
 *   - Universal SPIR-V signature matching & in-memory binary patching (aa_prepare / reconstruction)
 *   - Anti double-conversion BT.709 <-> BT.2020 guard
 *   - Compute pipeline module-identifier interception (forces creation from code)
 *   - Live GPU buffer-device-address settings buffer hot-reloaded from renodx-longshot.ini
 *   - Live status files (renodx-longshot-status.txt / .json) & one-shot/live shader dumping
 *
 * Compiled with -fno-exceptions -fno-rtti, no libvulkan.so.1 dependency, and no
 * GLIBC >= 2.35 / GLIBCXX >= 3.4.30 symbols.
 */

#if defined(__GLIBCXX__) || defined(__GNUC__)
#include <bits/c++config.h>
#undef _GLIBCXX_EXTERN_TEMPLATE
#define _GLIBCXX_EXTERN_TEMPLATE -1
#endif

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <embed/shaders.h>
#include <layer_version.h>

#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../../../utils/hash.hpp"
#include "../../zelda-oot-oz/shared.h"
#include "../spirv_match_patch.hpp"

#define CustomShaderEntry(crc32) {crc32, __##crc32}

#ifndef RENODX_LINUX_LAYER_VERSION_STR
#define RENODX_LINUX_LAYER_VERSION_STR "0.0.0.0"
#endif

// Forward declarations for the 3 exported Vulkan layer entry points.
extern "C" {
__attribute__((visibility("default"))) VkResult VKAPI_CALL
renodx_NegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct);
__attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL
renodx_GetInstanceProcAddr(VkInstance instance, const char* pName);
__attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL
renodx_GetDeviceProcAddr(VkDevice device, const char* pName);
}

namespace {

// ---------------------------------------------------------------------------
// ABI layout shared with zelda-oot-oz/shared.h and output_with_analysis.frag.slang
// ---------------------------------------------------------------------------
struct LongshotSettings {
  ShaderInjectData shader_injection = {};
  float aa_strength = 0.f;
};
static_assert(sizeof(LongshotSettings) == 18u * sizeof(float));
static_assert(sizeof(LongshotSettings) == 72u);

struct AnalysisControl {
  uint32_t flags = 0u;           // bit 0: metrics, bit 1: heatmap, bit 2: gamut CSP
  uint32_t write_slot = 0u;      // 0..2
  float heatmap_max_nits = 1000.f;
  uint32_t reserved[11] = {};
};
static_assert(sizeof(AnalysisControl) == 56u);

struct AnalysisSlot {
  uint32_t peak_rgb_x100 = 0u;
  uint32_t peak_lum_x100 = 0u;
  uint32_t min_lum_x10000 = 0xFFFFFFFFu;
  uint32_t sum_lum_lo = 0u;
  uint32_t sum_lum_hi = 0u;
  uint32_t sample_count = 0u;
  uint32_t count_bt709 = 0u;
  uint32_t count_dcip3 = 0u;
  uint32_t count_bt2020 = 0u;
  uint32_t count_above_sdr = 0u;
  uint32_t count_clipped = 0u;
  uint32_t reserved[5] = {};
  uint32_t hist[16] = {};
};
static_assert(sizeof(AnalysisSlot) == 128u);

struct SharedGpuBuffer {
  LongshotSettings settings = {};
  AnalysisControl control = {};
  AnalysisSlot slots[3] = {};
};
static_assert(offsetof(SharedGpuBuffer, control) == 72u);
static_assert(offsetof(SharedGpuBuffer, slots) == 128u);
static_assert(sizeof(SharedGpuBuffer) == 512u);

struct HdrAnalysisSnapshot {
  bool has_data = false;
  double peak_rgb_nits = 0.0;
  double peak_lum_nits = 0.0;
  double session_peak_rgb_nits = 0.0;
  double session_peak_lum_nits = 0.0;
  double avg_lum_nits = 0.0;
  double min_lum_nits = 0.0;
  double bt709_pct = 0.0;
  double dcip3_pct = 0.0;
  double bt2020_pct = 0.0;
  double above_sdr_pct = 0.0;
  double clipped_pct = 0.0;
  uint32_t sample_count = 0u;
  std::array<double, 16> hist_pct = {};
};

struct RawSettings {
  int preset_off = 0;
  float peak_nits = 1000.f;
  float game_nits = 203.f;
  float ui_nits = 203.f;
  int global_color_space = 1;  // 0 Vanilla, 1 BT709, 2 DCI-P3
  int tone_map_type = 1;       // 0 Vanilla, 1 PsychoV35
  int midgray_matching = 1;    // 0 Render, 1 Vanilla
  int vanilla_slope = 1;       // 0 Off, 1 On
  float cone_contrast = 50.f;
  float hue_clip = 50.f;
  float exposure = 1.f;
  float highlights = 50.f;
  float shadows = 50.f;
  float contrast = 50.f;
  float saturation = 50.f;
  float local_exposure = 0.f;
  float bloom = 50.f;
  float aa_strength = 0.f;
  int hdr_analysis = 1;          // 0 Off, 1 On
  int hdr_analysis_overlay = 0;  // 0 Off, 1 Heatmap Nits, 2 Gamut CSP
};

struct LongshotHdrRows {
  int mode = -1;
  int tone_mapper = -1;
};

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

struct Replacement {
  std::vector<uint32_t> code;
  std::atomic_flag reported = ATOMIC_FLAG_INIT;
};

// ---------------------------------------------------------------------------
// Dispatch key helper (Vulkan spec: loader dispatch table pointer is word 0)
// ---------------------------------------------------------------------------
inline void* DispatchKey(const void* handle) {
  return *reinterpret_cast<void* const*>(handle);
}

// ---------------------------------------------------------------------------
// Small dependency-free POSIX / string helpers (avoids std::filesystem,
// std::format, and glibc 2.38 __isoc23_strtol/strtoul)
// ---------------------------------------------------------------------------
std::string Trim(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  size_t b = s.size();
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

bool ParseIntAscii(const std::string& s, int* out) {
  const std::string t = Trim(s);
  if (t.empty()) return false;
  size_t i = 0;
  bool neg = false;
  if (t[i] == '-') {
    neg = true;
    ++i;
  } else if (t[i] == '+') {
    ++i;
  }
  if (i >= t.size()) return false;
  int64_t val = 0;
  for (; i < t.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(t[i]);
    if (c < '0' || c > '9') return false;
    val = val * 10 + (c - '0');
    if (val > 1000000000LL) return false;
  }
  *out = static_cast<int>(neg ? -val : val);
  return true;
}

bool ParseFloatAscii(const std::string& s, float* out) {
  const std::string t = Trim(s);
  if (t.empty()) return false;
  char* end = nullptr;
  const double v = std::strtod(t.c_str(), &end);
  if (end == t.c_str() || !std::isfinite(v)) return false;
  *out = static_cast<float>(v);
  return true;
}

float ClampFloat(float v, float lo, float hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

int ClampInt(int v, int lo, int hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

bool FileExists(const std::string& path) {
  struct stat st {};
  return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool IsDirectory(const std::string& path) {
  struct stat st {};
  return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool MakeDirsP(const std::string& path) {
  if (path.empty()) return false;
  std::string cur;
  cur.reserve(path.size());
  for (size_t i = 0; i < path.size(); ++i) {
    cur.push_back(path[i]);
    if (path[i] == '/' || i + 1 == path.size()) {
      if (cur == "/" || cur.empty()) continue;
      if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
        return false;
      }
    }
  }
  return IsDirectory(path);
}

bool IsDirWritable(const std::string& path) {
  return MakeDirsP(path) && access(path.c_str(), W_OK | X_OK) == 0;
}

std::string JoinPath(const std::string& a, const std::string& b) {
  if (a.empty()) return b;
  if (a.back() == '/') return a + b;
  return a + "/" + b;
}

std::string DirName(const std::string& path) {
  const size_t pos = path.find_last_of('/');
  if (pos == std::string::npos) return ".";
  if (pos == 0) return "/";
  return path.substr(0, pos);
}

std::string BaseName(const std::string& path) {
  const size_t pos = path.find_last_of('/');
  if (pos == std::string::npos) return path;
  return path.substr(pos + 1);
}

std::string GetExePath() {
  char buf[PATH_MAX] = {};
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n <= 0) return {};
  buf[n] = '\0';
  return std::string(buf);
}

std::string JsonEscape(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char hex[8];
          std::snprintf(hex, sizeof(hex), "\\u%04x", c);
          out += hex;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  return out;
}

std::string NowTimestamp() {
  const time_t now = time(nullptr);
  struct tm tm_buf {};
  localtime_r(&now, &tm_buf);
  char buf[80];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
  return std::string(buf);
}

bool AtomicWriteFile(const std::string& path, const std::string& content) {
  const std::string tmp = path + ".tmp";
  FILE* fp = std::fopen(tmp.c_str(), "wb");
  if (!fp) return false;
  const bool ok = (content.empty() || std::fwrite(content.data(), 1, content.size(), fp) == content.size())
                  && std::fflush(fp) == 0;
  const int close_rc = std::fclose(fp);
  if (!ok || close_rc != 0) {
    unlink(tmp.c_str());
    return false;
  }
  if (rename(tmp.c_str(), path.c_str()) != 0) {
    unlink(tmp.c_str());
    return false;
  }
  return true;
}

bool NonEmptyEnv(const char* name, std::string* out) {
  const char* v = std::getenv(name);
  if (!v || !v[0]) return false;
  if (out) *out = v;
  return true;
}

// ---------------------------------------------------------------------------
// Settings conversion (exact parity with addon.cpp)
// ---------------------------------------------------------------------------
LongshotSettings BuildLiveSettings(const RawSettings& r) {
  RawSettings eff = r;
  if (r.preset_off != 0) {
    // Exact OnPresetOff() values from addon.cpp
    eff.tone_map_type = 0;
    eff.exposure = 1.f;
    eff.peak_nits = 1000.f;
    eff.game_nits = 203.f;
    eff.ui_nits = 203.f;
    eff.highlights = 50.f;
    eff.shadows = 50.f;
    eff.contrast = 50.f;
    eff.saturation = 50.f;
    eff.cone_contrast = 50.f;
    eff.global_color_space = 0;
    eff.hue_clip = 0.f;
    eff.midgray_matching = 1;
    eff.vanilla_slope = 1;
    eff.local_exposure = 50.f;
    eff.bloom = 50.f;
    eff.aa_strength = 100.f;
  }

  uint32_t cs_bits = 0u;
  if (eff.global_color_space == 1) cs_bits = 4u;
  else if (eff.global_color_space == 2) cs_bits = 8u;
  const uint32_t midgray_bit = (eff.midgray_matching != 0) ? 1u : 0u;
  const uint32_t slope_bit = (eff.vanilla_slope != 0) ? 2u : 0u;

  LongshotSettings out = {};
  out.shader_injection.tone_map_type =
      (eff.tone_map_type == 1) ? RENODX_TONE_MAP_TYPE_PSYCHOV35 : RENODX_TONE_MAP_TYPE_VANILLA;
  out.shader_injection.peak_white_nits = ClampFloat(eff.peak_nits, 48.f, 4000.f);
  out.shader_injection.diffuse_white_nits = ClampFloat(eff.game_nits, 48.f, 500.f);
  out.shader_injection.graphics_white_nits = ClampFloat(eff.ui_nits, 48.f, 500.f);
  out.shader_injection.tone_map_highlights = ClampFloat(eff.highlights, 0.f, 100.f) * 0.02f;
  out.shader_injection.tone_map_shadows = ClampFloat(eff.shadows, 0.f, 100.f) * 0.02f;
  out.shader_injection.tone_map_contrast = ClampFloat(eff.contrast, 0.f, 100.f) * 0.02f;
  out.shader_injection.tone_map_saturation = ClampFloat(eff.saturation, 0.f, 100.f) * 0.02f;
  out.shader_injection.tone_map_cone_contrast = ClampFloat(eff.cone_contrast, 0.f, 100.f) * 0.02f;
  out.shader_injection.bloom_strength = ClampFloat(eff.bloom, 0.f, 100.f) * 0.02f;
  out.shader_injection.custom_hue_clip = ClampFloat(eff.hue_clip, 0.f, 100.f) * 0.01f;
  out.shader_injection.custom_flags = std::bit_cast<float>(midgray_bit | slope_bit | cs_bits);
  out.shader_injection.local_exposure = ClampFloat(eff.local_exposure, 0.f, 100.f) * 0.02f;
  out.shader_injection.tone_map_exposure = ClampFloat(eff.exposure, 0.f, 2.f);
  out.shader_injection.adaptation_target = 0.f;
  out.shader_injection.adaptation_min_stops = 0.f;
  out.shader_injection.adaptation_max_stops = 0.f;
  out.aa_strength = ClampFloat(eff.aa_strength, 0.f, 100.f) * 0.01f;
  return out;
}

std::string DefaultIniContent() {
  return
      "; Configuration RenoDX HDR pour Longshot (Linux Vulkan Layer)\n"
      "; Relu automatiquement a chaud pendant le jeu (~4x/s).\n"
      "\n"
      "[RenoDX]\n"
      "; --- Options ---\n"
      "PresetOff=0\n"
      "; --- Output ---\n"
      "ToneMapPeakNits=1000\n"
      "ToneMapGameNits=203\n"
      "ToneMapUINits=203\n"
      "GlobalColorSpace=1\n"
      "; --- Grading ---\n"
      "ToneMapTypeV3=1\n"
      "MidgrayMatching=1\n"
      "VanillaSlope=1\n"
      "ColorGradeConeContrast=50\n"
      "FxGameHueClip=50\n"
      "ColorGradeExposure=1.00\n"
      "ColorGradeHighlights=50\n"
      "ColorGradeShadows=50\n"
      "ColorGradeContrast=50\n"
      "ColorGradeSaturation=50\n"
      "; --- Effects ---\n"
      "FxLocalExposure=0\n"
      "FxBloom=50\n"
      "DebugAAStrength=0\n"
      "; --- HDR Analysis (style Lilium) ---\n"
      "; 1 = actif (calcul Peak RGB/MaxCLL, FALL, Min, Gamut %, Histogramme), 0 = desactive\n"
      "HdrAnalysis=1\n"
      "; Overlay visuel en jeu : 0 = Off, 1 = Heatmap Nits, 2 = Gamut CSP\n"
      "HdrAnalysisOverlay=0\n";
}

RawSettings ParseIniFile(const std::string& path) {
  RawSettings r = {};
  std::ifstream in(path);
  if (!in) return r;
  std::string line;
  while (std::getline(in, line)) {
    const std::string t = Trim(line);
    if (t.empty() || t[0] == ';' || t[0] == '#' || t[0] == '[') continue;
    const size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = Trim(t.substr(0, eq));
    const std::string val = Trim(t.substr(eq + 1));
    int iv = 0;
    float fv = 0.f;
    if (key == "PresetOff" && ParseIntAscii(val, &iv)) r.preset_off = ClampInt(iv, 0, 1);
    else if (key == "ToneMapPeakNits" && ParseFloatAscii(val, &fv)) r.peak_nits = ClampFloat(fv, 48.f, 4000.f);
    else if (key == "ToneMapGameNits" && ParseFloatAscii(val, &fv)) r.game_nits = ClampFloat(fv, 48.f, 500.f);
    else if (key == "ToneMapUINits" && ParseFloatAscii(val, &fv)) r.ui_nits = ClampFloat(fv, 48.f, 500.f);
    else if (key == "GlobalColorSpace" && ParseIntAscii(val, &iv)) r.global_color_space = ClampInt(iv, 0, 2);
    else if (key == "ToneMapTypeV3" && ParseIntAscii(val, &iv)) r.tone_map_type = ClampInt(iv, 0, 1);
    else if (key == "MidgrayMatching" && ParseIntAscii(val, &iv)) r.midgray_matching = ClampInt(iv, 0, 1);
    else if (key == "VanillaSlope" && ParseIntAscii(val, &iv)) r.vanilla_slope = ClampInt(iv, 0, 1);
    else if (key == "ColorGradeConeContrast" && ParseFloatAscii(val, &fv)) r.cone_contrast = ClampFloat(fv, 0.f, 100.f);
    else if (key == "FxGameHueClip" && ParseFloatAscii(val, &fv)) r.hue_clip = ClampFloat(fv, 0.f, 100.f);
    else if (key == "ColorGradeExposure" && ParseFloatAscii(val, &fv)) r.exposure = ClampFloat(fv, 0.f, 2.f);
    else if (key == "ColorGradeHighlights" && ParseFloatAscii(val, &fv)) r.highlights = ClampFloat(fv, 0.f, 100.f);
    else if (key == "ColorGradeShadows" && ParseFloatAscii(val, &fv)) r.shadows = ClampFloat(fv, 0.f, 100.f);
    else if (key == "ColorGradeContrast" && ParseFloatAscii(val, &fv)) r.contrast = ClampFloat(fv, 0.f, 100.f);
    else if (key == "ColorGradeSaturation" && ParseFloatAscii(val, &fv)) r.saturation = ClampFloat(fv, 0.f, 100.f);
    else if (key == "FxLocalExposure" && ParseFloatAscii(val, &fv)) r.local_exposure = ClampFloat(fv, 0.f, 100.f);
    else if (key == "FxBloom" && ParseFloatAscii(val, &fv)) r.bloom = ClampFloat(fv, 0.f, 100.f);
    else if (key == "DebugAAStrength" && ParseFloatAscii(val, &fv)) r.aa_strength = ClampFloat(fv, 0.f, 100.f);
    else if (key == "HdrAnalysis" && ParseIntAscii(val, &iv)) r.hdr_analysis = ClampInt(iv, 0, 1);
    else if (key == "HdrAnalysisOverlay" && ParseIntAscii(val, &iv)) r.hdr_analysis_overlay = ClampInt(iv, 0, 2);
  }
  return r;
}

// ---------------------------------------------------------------------------
// Global layer state (logging, config paths, role status, dump state)
// ---------------------------------------------------------------------------
struct GlobalState {
  std::mutex log_mu;
  bool log_initialized = false;
  std::string exe_path;
  std::string exe_dir;
  std::string config_dir;
  std::string ini_path;
  std::string log_path;
  std::string status_txt_path;
  std::string status_json_path;

  std::mutex settings_mu;
  RawSettings raw_settings = {};
  LongshotSettings live_settings = BuildLiveSettings({});
  bool ini_stat_valid = false;
  struct timespec ini_mtime = {};
  off_t ini_size = 0;

  std::atomic_bool hdr_output{false};
  std::atomic<VkColorSpaceKHR> active_color_space{VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
  std::atomic<uint64_t> settings_address{0u};
  std::atomic<size_t> embedded_count{0u};
  std::atomic_bool layer_active{false};
  std::atomic<int> hdr_mode{-1};
  std::atomic<int> hdr_tone_mapper{-1};

  std::atomic_bool analysis_enabled{false};
  std::atomic<int> analysis_overlay{0};
  std::mutex analysis_mu;
  HdrAnalysisSnapshot analysis_snapshot = {};

  std::mutex gpu_name_mu;
  std::string gpu_name;

  std::mutex status_mu;
  std::array<RoleStatus, 8> role_status = {};
  std::atomic_bool status_dirty{true};
  std::chrono::steady_clock::time_point last_status_write{};

  std::mutex dump_mu;
  std::string dump_folder;
  std::unordered_set<uint32_t> dumped;
  std::atomic_bool dump_active{false};
  std::atomic_bool dump_one_shot_session{false};
  std::atomic_bool dump_armed_next_launch{false};
  std::atomic<uint32_t> dumped_count{0u};

  std::mutex dynamic_mu;
  std::unordered_set<uint32_t> dynamic_reported;
  std::atomic_flag identifiers_reported = ATOMIC_FLAG_INIT;

  std::chrono::steady_clock::time_point last_analysis_150ms{};
  std::chrono::steady_clock::time_point last_poll_250ms{};
  std::chrono::steady_clock::time_point last_hdr_read_2s{};
  std::mutex present_mu;
};

GlobalState& State() {
  static GlobalState* g = new GlobalState();
  return *g;
}

void EnsurePathsInitialized() {
  GlobalState& g = State();
  const std::lock_guard<std::mutex> lock(g.log_mu);
  if (g.log_initialized) return;

  g.exe_path = GetExePath();
  g.exe_dir = g.exe_path.empty() ? "." : DirName(g.exe_path);

  std::string chosen_dir;
  std::string env_dir;
  if (NonEmptyEnv("RENODX_LONGSHOT_DIR", &env_dir) && IsDirWritable(env_dir)) {
    chosen_dir = env_dir;
  }
  if (chosen_dir.empty()) {
    std::string xdg;
    std::string home;
    if (NonEmptyEnv("XDG_CONFIG_HOME", &xdg)) {
      const std::string cand = JoinPath(xdg, "renodx-zelda-oot-longshot");
      if (IsDirWritable(cand)) chosen_dir = cand;
    } else if (NonEmptyEnv("HOME", &home)) {
      const std::string cand = JoinPath(home, ".config/renodx-zelda-oot-longshot");
      if (IsDirWritable(cand)) chosen_dir = cand;
    }
  }
  if (chosen_dir.empty()) {
    std::string profile;
    if (NonEmptyEnv("LONGSHOT_PROFILE", &profile)) {
      const std::string cand = JoinPath(profile, "renodx");
      if (IsDirWritable(cand)) chosen_dir = cand;
    }
  }
  if (chosen_dir.empty()) {
    const std::string cand = JoinPath(g.exe_dir, "renodx");
    if (IsDirWritable(cand)) chosen_dir = cand;
    else chosen_dir = g.exe_dir;
  }

  g.config_dir = chosen_dir;
  std::string env_cfg;
  if (NonEmptyEnv("RENODX_LONGSHOT_CONFIG", &env_cfg)) {
    g.ini_path = env_cfg;
  } else {
    g.ini_path = JoinPath(g.config_dir, "renodx-longshot.ini");
  }
  g.log_path = JoinPath(g.config_dir, "renodx-longshot.log");
  g.status_txt_path = JoinPath(g.config_dir, "renodx-longshot-status.txt");
  g.status_json_path = JoinPath(g.config_dir, "renodx-longshot-status.json");

  if (!FileExists(g.ini_path)) {
    AtomicWriteFile(g.ini_path, DefaultIniContent());
  }

  FILE* fp = std::fopen(g.log_path.c_str(), "wb");
  if (fp) {
    std::fprintf(fp, "[%s] [INFO] zelda-oot-longshot Linux Vulkan layer v%s\n",
                 NowTimestamp().c_str(), RENODX_LINUX_LAYER_VERSION_STR);
    std::fprintf(fp, "[%s] [INFO] Executable: %s\n", NowTimestamp().c_str(), g.exe_path.c_str());
    std::fprintf(fp, "[%s] [INFO] Config dir: %s\n", NowTimestamp().c_str(), g.config_dir.c_str());
    std::fprintf(fp, "[%s] [INFO] Settings INI: %s\n", NowTimestamp().c_str(), g.ini_path.c_str());
    std::fclose(fp);
  }
  g.log_initialized = true;
}

void LogLine(const char* level, const std::string& msg) {
  EnsurePathsInitialized();
  GlobalState& g = State();
  const std::lock_guard<std::mutex> lock(g.log_mu);
  FILE* fp = std::fopen(g.log_path.c_str(), "ab");
  if (fp) {
    std::fprintf(fp, "[%s] [%s] %s\n", NowTimestamp().c_str(), level, msg.c_str());
    std::fclose(fp);
  }
  std::fprintf(stderr, "[renodx-longshot] [%s] %s\n", level, msg.c_str());
}

void LogFmt(const char* level, const char* fmt, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  LogLine(level, buf);
}

bool ReloadIniIfChanged(bool force, LongshotSettings* out_live, RawSettings* out_raw = nullptr) {
  GlobalState& g = State();
  struct stat st {};
  const bool exists = (stat(g.ini_path.c_str(), &st) == 0);
  const std::lock_guard<std::mutex> lock(g.settings_mu);
  if (!force && exists && g.ini_stat_valid
      && st.st_mtim.tv_sec == g.ini_mtime.tv_sec
      && st.st_mtim.tv_nsec == g.ini_mtime.tv_nsec
      && st.st_size == g.ini_size) {
    if (out_live) *out_live = g.live_settings;
    if (out_raw) *out_raw = g.raw_settings;
    return false;
  }
  if (exists) {
    g.raw_settings = ParseIniFile(g.ini_path);
    g.live_settings = BuildLiveSettings(g.raw_settings);
    g.ini_mtime = st.st_mtim;
    g.ini_size = st.st_size;
    g.ini_stat_valid = true;
  } else if (force) {
    g.live_settings = BuildLiveSettings(g.raw_settings);
  }
  if (out_live) *out_live = g.live_settings;
  if (out_raw) *out_raw = g.raw_settings;
  return true;
}

bool ShouldReportDynamic(uint32_t shader_hash) {
  GlobalState& g = State();
  const std::lock_guard<std::mutex> lock(g.dynamic_mu);
  return g.dynamic_reported.insert(shader_hash).second;
}

void ReadLongshotHdrConfig(bool force_log) {
  GlobalState& g = State();
  LongshotHdrRows rows = {};
  std::vector<std::string> candidates;
  std::string profile;
  if (NonEmptyEnv("LONGSHOT_PROFILE", &profile)) {
    candidates.push_back(JoinPath(profile, "settings/settings.toml"));
  }
  if (!g.exe_dir.empty()) {
    candidates.push_back(JoinPath(DirName(g.exe_dir), "longshot_options.ini"));
    candidates.push_back(JoinPath(g.exe_dir, "settings/settings.toml"));
  }
  std::string home;
  if (NonEmptyEnv("HOME", &home)) {
    candidates.push_back(JoinPath(home, ".local/share/longshot/profiles/default/settings/settings.toml"));
  }

  for (const auto& path : candidates) {
    std::ifstream in(path);
    if (!in) continue;
    const bool is_toml = path.size() >= 5 && path.compare(path.size() - 5, 5, ".toml") == 0;
    bool in_hdr_table = !is_toml;
    bool found_any = false;
    std::string line;
    while (std::getline(in, line)) {
      const std::string t = Trim(line);
      if (is_toml && !t.empty() && t[0] == '[') {
        in_hdr_table = (t.rfind("[\"system/hdr\"]", 0) == 0);
        continue;
      }
      if (!in_hdr_table) continue;
      if (is_toml && t.rfind("hdr = ", 0) == 0) {
        found_any = true;
        if (t.find("native") != std::string::npos) rows.mode = 2;
        else if (t.find("expanded") != std::string::npos) rows.mode = 1;
        else rows.mode = 0;
      } else if (is_toml && t.rfind("hdr_tone_mapper = ", 0) == 0) {
        found_any = true;
        rows.tone_mapper = (t.find("psychov35") != std::string::npos) ? 1 : 0;
      } else if (!is_toml && t.rfind("hdr=", 0) == 0) {
        found_any = true;
        int v = -1;
        if (ParseIntAscii(t.substr(4), &v)) rows.mode = v;
      } else if (!is_toml && t.rfind("hdr_tone_mapper=", 0) == 0) {
        found_any = true;
        int v = -1;
        if (ParseIntAscii(t.substr(16), &v)) rows.tone_mapper = v;
      }
    }
    if (found_any) break;
  }

  const int prev_mode = g.hdr_mode.exchange(rows.mode, std::memory_order_relaxed);
  const int prev_tm = g.hdr_tone_mapper.exchange(rows.tone_mapper, std::memory_order_relaxed);
  if (force_log || prev_mode != rows.mode || prev_tm != rows.tone_mapper) {
    LogFmt("INFO", "Longshot HDR %d (2 Native), tone mapper %d (1 PsychoV35)", rows.mode, rows.tone_mapper);
    g.status_dirty.store(true, std::memory_order_release);
  }
}

const char* MethodToJson(RoleMethod m) {
  switch (m) {
    case RoleMethod::kExactHash: return "exact";
    case RoleMethod::kUniversalMatch: return "universal";
    case RoleMethod::kMemoryPatched: return "patched";
    case RoleMethod::kSkippedWideGamut: return "skipped_wide_gamut";
    case RoleMethod::kPending:
    default: return "pending";
  }
}

const char* ColorSpaceLabel(VkColorSpaceKHR cs) {
  if (cs == VK_COLOR_SPACE_HDR10_ST2084_EXT) return "HDR10 (PQ BT.2020)";
  if (cs == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) return "scRGB (Linear FP16)";
  return "SDR (HDR inactif)";
}

void WriteStatusFiles(bool force) {
  GlobalState& g = State();
  const auto now = std::chrono::steady_clock::now();
  if (!force && !g.status_dirty.load(std::memory_order_acquire)) return;
  if (!force && g.last_status_write.time_since_epoch().count() != 0
      && (now - g.last_status_write) < std::chrono::milliseconds(120)) {
    return;
  }
  g.status_dirty.store(false, std::memory_order_release);
  g.last_status_write = now;

  std::array<RoleStatus, 8> snapshot = {};
  {
    const std::lock_guard<std::mutex> lock(g.status_mu);
    snapshot = g.role_status;
  }
  std::string gpu;
  {
    const std::lock_guard<std::mutex> lock(g.gpu_name_mu);
    gpu = g.gpu_name;
  }
  std::string dump_folder_name;
  {
    const std::lock_guard<std::mutex> lock(g.dump_mu);
    dump_folder_name = g.dump_folder.empty() ? "" : BaseName(g.dump_folder);
  }
  HdrAnalysisSnapshot ana = {};
  {
    const std::lock_guard<std::mutex> lock(g.analysis_mu);
    ana = g.analysis_snapshot;
  }

  const bool active = g.layer_active.load(std::memory_order_relaxed);
  const bool is_hdr = g.hdr_output.load(std::memory_order_relaxed);
  const VkColorSpaceKHR active_cs = g.active_color_space.load(std::memory_order_relaxed);
  const char* hdr_label = ColorSpaceLabel(active_cs);
  const uint64_t addr = g.settings_address.load(std::memory_order_acquire);
  const int ls_mode = g.hdr_mode.load(std::memory_order_relaxed);
  const int ls_tm = g.hdr_tone_mapper.load(std::memory_order_relaxed);
  const bool ana_enabled = g.analysis_enabled.load(std::memory_order_relaxed);
  const int ana_overlay = g.analysis_overlay.load(std::memory_order_relaxed);
  const bool is_dumping = g.dump_active.load(std::memory_order_relaxed);
  const bool is_armed = g.dump_armed_next_launch.load(std::memory_order_relaxed)
                        || FileExists(JoinPath(g.config_dir, "renodx-dump-once.flag"));
  const uint32_t dcount = g.dumped_count.load(std::memory_order_relaxed);
  const size_t emb_count = g.embedded_count.load(std::memory_order_relaxed);

  const auto& aa = snapshot[static_cast<size_t>(zelda_longshot_spirv::ShaderRole::kAa)];
  const auto& dlss = snapshot[static_cast<size_t>(zelda_longshot_spirv::ShaderRole::kDlssOutput)];
  const auto& recon = snapshot[static_cast<size_t>(zelda_longshot_spirv::ShaderRole::kReconstruction)];
  const bool aa_ok = aa.method != RoleMethod::kPending;
  const bool out_up_replaced = dlss.method == RoleMethod::kExactHash
                               || dlss.method == RoleMethod::kUniversalMatch
                               || recon.method == RoleMethod::kExactHash
                               || recon.method == RoleMethod::kMemoryPatched;
  const bool mismatch = out_up_replaced && !aa_ok;

  struct RowDesc {
    zelda_longshot_spirv::ShaderRole role;
    const char* name;
    bool optional_idle;
  };
  static constexpr std::array<RowDesc, 7> kRows = {{
      {zelda_longshot_spirv::ShaderRole::kOutput, "HDR10 Output", false},
      {zelda_longshot_spirv::ShaderRole::kScene, "Scene (PsychoV35)", false},
      {zelda_longshot_spirv::ShaderRole::kSceneLocalExposure, "Local Exposure", true},
      {zelda_longshot_spirv::ShaderRole::kAa, "AA", false},
      {zelda_longshot_spirv::ShaderRole::kAaPrepare, "AA Prepare", false},
      {zelda_longshot_spirv::ShaderRole::kDlssOutput, "Upscaler Output", false},
      {zelda_longshot_spirv::ShaderRole::kReconstruction, "Reconstruction", true},
  }};

  char addr_buf[32];
  std::snprintf(addr_buf, sizeof(addr_buf), "0x%llX", static_cast<unsigned long long>(addr));

  // Plain text status
  std::string txt;
  txt += std::string("RenoDX Longshot Linux v") + RENODX_LINUX_LAYER_VERSION_STR
         + (active ? " [active]\n" : " [stopped]\n");
  txt += "Updated: " + NowTimestamp() + "\n";
  txt += "GPU: " + (gpu.empty() ? std::string("-") : gpu) + "\n";
  txt += std::string("Output: ") + hdr_label + "\n";
  txt += std::string("Settings buffer: ") + (addr != 0u ? (std::string("active (") + addr_buf + ")") : "inactive") + "\n";
  if (ls_mode == 2 && ls_tm == 1) {
    txt += "Longshot HDR: Native + PsychoV35\n";
  } else if (ls_mode == -1 && ls_tm == -1) {
    txt += "Longshot HDR: reading config...\n";
  } else {
    char lbuf[128];
    std::snprintf(lbuf, sizeof(lbuf), "Longshot HDR: mode=%d, tone_mapper=%d (need 2 / 1)\n", ls_mode, ls_tm);
    txt += lbuf;
  }
  if (mismatch) {
    txt += "WARNING: Upscaler/Reconstruction replaced without AA — possible BT.2020 color mismatch!\n";
  }
  txt += "--- HDR Analysis ---\n";
  if (!ana_enabled) {
    txt += "Analysis: Off\n";
  } else if (!ana.has_data) {
    txt += "Analysis: waiting for frames...\n";
  } else {
    char abuf[256];
    std::snprintf(abuf, sizeof(abuf),
                  "Peak RGB (MaxCLL): %.1f nits (Session max: %.1f nits)\n"
                  "Peak Y: %.1f nits | Avg (FALL): %.1f nits | Min: %.4f nits\n"
                  "Gamut: BT.709 %.1f%% | DCI-P3 %.1f%% | BT.2020 %.1f%%\n"
                  "> SDR: %.1f%% | Clipped: %.2f%% | Samples: %u | Overlay: %d\n",
                  ana.peak_rgb_nits, ana.session_peak_rgb_nits,
                  ana.peak_lum_nits, ana.avg_lum_nits, ana.min_lum_nits,
                  ana.bt709_pct, ana.dcip3_pct, ana.bt2020_pct,
                  ana.above_sdr_pct, ana.clipped_pct, ana.sample_count, ana_overlay);
    txt += abuf;
  }
  txt += "--- Shaders ---\n";

  // JSON status
  std::string js = "{\n";
  js += std::string("  \"active\": ") + (active ? "true" : "false") + ",\n";
  js += "  \"version\": \"" + JsonEscape(RENODX_LINUX_LAYER_VERSION_STR) + "\",\n";
  js += "  \"updated\": \"" + JsonEscape(NowTimestamp()) + "\",\n";
  js += "  \"gpu\": \"" + JsonEscape(gpu) + "\",\n";
  js += std::string("  \"hdr_output\": ") + (is_hdr ? "true" : "false") + ",\n";
  js += "  \"hdr_output_label\": \"" + JsonEscape(hdr_label) + "\",\n";
  js += "  \"settings_address\": \"" + std::string(addr_buf) + "\",\n";
  js += "  \"longshot_hdr_mode\": " + std::to_string(ls_mode) + ",\n";
  js += "  \"longshot_hdr_tone_mapper\": " + std::to_string(ls_tm) + ",\n";
  js += "  \"embedded_shaders\": " + std::to_string(emb_count) + ",\n";
  js += std::string("  \"mismatch_warning\": ") + (mismatch ? "true" : "false") + ",\n";
  js += std::string("  \"dump_active\": ") + (is_dumping ? "true" : "false") + ",\n";
  js += std::string("  \"dump_armed\": ") + (is_armed ? "true" : "false") + ",\n";
  js += "  \"dump_folder\": \"" + JsonEscape(dump_folder_name) + "\",\n";
  js += "  \"dumped_count\": " + std::to_string(dcount) + ",\n";

  char jana[512];
  std::snprintf(
      jana, sizeof(jana),
      "  \"hdr_analysis\": {\n"
      "    \"enabled\": %s,\n"
      "    \"overlay\": %d,\n"
      "    \"has_data\": %s,\n"
      "    \"peak_rgb_nits\": %.2f,\n"
      "    \"peak_lum_nits\": %.2f,\n"
      "    \"session_peak_rgb_nits\": %.2f,\n"
      "    \"session_peak_lum_nits\": %.2f,\n"
      "    \"avg_lum_nits\": %.2f,\n"
      "    \"min_lum_nits\": %.4f,\n"
      "    \"bt709_pct\": %.2f,\n"
      "    \"dcip3_pct\": %.2f,\n"
      "    \"bt2020_pct\": %.2f,\n"
      "    \"above_sdr_pct\": %.2f,\n"
      "    \"clipped_pct\": %.3f,\n"
      "    \"sample_count\": %u,\n",
      ana_enabled ? "true" : "false",
      ana_overlay,
      ana.has_data ? "true" : "false",
      ana.peak_rgb_nits, ana.peak_lum_nits,
      ana.session_peak_rgb_nits, ana.session_peak_lum_nits,
      ana.avg_lum_nits, ana.min_lum_nits,
      ana.bt709_pct, ana.dcip3_pct, ana.bt2020_pct,
      ana.above_sdr_pct, ana.clipped_pct, ana.sample_count);
  js += jana;
  js += "    \"hist_pct\": [";
  for (size_t i = 0; i < 16; ++i) {
    char hb[32];
    std::snprintf(hb, sizeof(hb), i == 0 ? "%.2f" : ", %.2f", ana.hist_pct[i]);
    js += hb;
  }
  js += "],\n";
  js += "    \"hist_labels\": [\"0\", \"0.1\", \"1\", \"10\", \"50\", \"100\", \"203\", \"300\", \"400\", \"600\", \"800\", \"1k\", \"1.5k\", \"2k\", \"4k\", \"4k+\"]\n";
  js += "  },\n";

  js += "  \"roles\": [\n";

  for (size_t i = 0; i < kRows.size(); ++i) {
    const auto& row = kRows[i];
    const auto& st = snapshot[static_cast<size_t>(row.role)];
    char detail[160];
    switch (st.method) {
      case RoleMethod::kExactHash:
        std::snprintf(detail, sizeof(detail), "exact 0x%08X", st.seen_hash);
        break;
      case RoleMethod::kUniversalMatch:
        std::snprintf(detail, sizeof(detail), "universal 0x%08X -> 0x%08X", st.seen_hash, st.target_hash);
        break;
      case RoleMethod::kMemoryPatched:
        std::snprintf(detail, sizeof(detail), "patched 0x%08X (%u ops)", st.seen_hash, st.patched_ops);
        break;
      case RoleMethod::kSkippedWideGamut:
        std::snprintf(detail, sizeof(detail), "native wide-gamut 0x%08X (skipped)", st.seen_hash);
        break;
      case RoleMethod::kPending:
      default:
        std::snprintf(detail, sizeof(detail), "%s", row.optional_idle ? "idle" : "waiting...");
        break;
    }
    txt += std::string(row.name) + ": " + detail + "\n";

    char hseen[16];
    char htarget[16];
    std::snprintf(hseen, sizeof(hseen), "0x%08X", st.seen_hash);
    std::snprintf(htarget, sizeof(htarget), "0x%08X", st.target_hash);
    js += "    {\"name\": \"" + JsonEscape(row.name)
          + "\", \"method\": \"" + MethodToJson(st.method)
          + "\", \"seen_hash\": \"" + hseen
          + "\", \"target_hash\": \"" + htarget
          + "\", \"patched_ops\": " + std::to_string(st.patched_ops)
          + ", \"detail\": \"" + JsonEscape(detail) + "\"}"
          + (i + 1 < kRows.size() ? ",\n" : "\n");
  }
  txt += "--- Dump ---\n";
  if (is_dumping) {
    char dbuf[160];
    std::snprintf(dbuf, sizeof(dbuf), "Shader dump: ON (%u files -> %s)\n",
                  dcount, dump_folder_name.empty() ? "renodx-dump" : dump_folder_name.c_str());
    txt += dbuf;
  } else if (is_armed) {
    txt += "Shader dump: armed for next launch (1x, auto-off)\n";
  } else {
    txt += "Shader dump: Off\n";
  }

  js += "  ]\n}\n";

  AtomicWriteFile(g.status_txt_path, txt);
  AtomicWriteFile(g.status_json_path, js);
}

void RecordRoleStatus(zelda_longshot_spirv::ShaderRole role, RoleMethod method,
                      uint32_t seen_hash, uint32_t target_hash = 0u, uint32_t patched_ops = 0u) {
  const auto index = static_cast<size_t>(role);
  GlobalState& g = State();
  if (index == 0u || index >= g.role_status.size()) return;
  bool changed = false;
  {
    const std::lock_guard<std::mutex> lock(g.status_mu);
    auto& slot = g.role_status[index];
    changed = (slot.method != method || slot.seen_hash != seen_hash
               || slot.target_hash != target_hash || slot.patched_ops != patched_ops);
    slot = {
        .method = method,
        .seen_hash = seen_hash,
        .target_hash = target_hash,
        .patched_ops = patched_ops,
    };
  }
  if (changed) {
    g.status_dirty.store(true, std::memory_order_release);
    WriteStatusFiles(true);
  }
}

void InitDumpOnDeviceCreate() {
  GlobalState& g = State();
  const std::lock_guard<std::mutex> lock(g.dump_mu);
  g.dump_folder.clear();
  g.dumped.clear();
  g.dumped_count.store(0u, std::memory_order_relaxed);
  g.dump_active.store(false, std::memory_order_relaxed);
  g.dump_one_shot_session.store(false, std::memory_order_relaxed);
  g.dump_armed_next_launch.store(false, std::memory_order_relaxed);

  const std::string cfg_marker = JoinPath(g.config_dir, "renodx-dump-once.flag");
  const std::string exe_marker = JoinPath(g.exe_dir, "renodx-dump-once.flag");
  const std::string exe_manual = JoinPath(g.exe_dir, "renodx-dump");
  const std::string cfg_manual = JoinPath(g.config_dir, "renodx-dump");

  if (FileExists(cfg_marker) || FileExists(exe_marker)) {
    const std::string base = FileExists(cfg_marker) ? g.config_dir : g.exe_dir;
    unlink(cfg_marker.c_str());
    unlink(exe_marker.c_str());
    const std::string once_folder = JoinPath(base, "renodx-dump-once");
    if (MakeDirsP(once_folder)) {
      g.dump_folder = once_folder;
      g.dump_active.store(true, std::memory_order_relaxed);
      g.dump_one_shot_session.store(true, std::memory_order_relaxed);
      LogFmt("INFO", "one-shot shader dump active -> %s (auto-disarmed for next launch)", once_folder.c_str());
    } else {
      LogFmt("WARN", "could not create one-shot dump folder %s", once_folder.c_str());
    }
  } else if (IsDirectory(exe_manual)) {
    g.dump_folder = exe_manual;
    g.dump_active.store(true, std::memory_order_relaxed);
    LogFmt("INFO", "unreplaced programs written to %s", exe_manual.c_str());
  } else if (IsDirectory(cfg_manual)) {
    g.dump_folder = cfg_manual;
    g.dump_active.store(true, std::memory_order_relaxed);
    LogFmt("INFO", "unreplaced programs written to %s", cfg_manual.c_str());
  }
}

void DumpShader(uint32_t shader_hash, const VkShaderModuleCreateInfo& create_info) {
  const std::span<const uint32_t> code(create_info.pCode, create_info.codeSize / sizeof(uint32_t));
  size_t at = 5u;
  while (at < code.size() && (code[at] >> 16u) != 0u && (code[at] & 0xFFFFu) != 15u) at += code[at] >> 16u;
  // OpEntryPoint execution model: 4 Fragment, 5 GLCompute
  if (at + 1u >= code.size() || (code[at + 1u] != 4u && code[at + 1u] != 5u)) return;

  GlobalState& g = State();
  bool wrote = false;
  {
    const std::lock_guard<std::mutex> lock(g.dump_mu);
    if (g.dump_folder.empty()) return;
    if (!g.dumped.insert(shader_hash).second) return;
    char fname[32];
    std::snprintf(fname, sizeof(fname), "0x%08X.spv", shader_hash);
    const std::string out_path = JoinPath(g.dump_folder, fname);
    FILE* fp = std::fopen(out_path.c_str(), "wb");
    if (fp) {
      wrote = std::fwrite(create_info.pCode, 1, create_info.codeSize, fp) == create_info.codeSize;
      if (std::fclose(fp) != 0) wrote = false;
      if (wrote) g.dumped_count.fetch_add(1u, std::memory_order_relaxed);
    }
  }
  if (wrote) {
    g.status_dirty.store(true, std::memory_order_release);
    WriteStatusFiles(false);
  }
}

// ---------------------------------------------------------------------------
// Per-instance and per-device dispatch tables
// ---------------------------------------------------------------------------
struct InstanceData {
  PFN_vkGetInstanceProcAddr next_gipa = nullptr;
  uint32_t api_version = VK_API_VERSION_1_0;
  PFN_vkDestroyInstance DestroyInstance = nullptr;
  PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties = nullptr;
  PFN_vkGetPhysicalDeviceFeatures2 GetPhysicalDeviceFeatures2 = nullptr;
  PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
};

struct DeviceData {
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr next_gdpa = nullptr;
  PFN_vkDestroyDevice DestroyDevice = nullptr;
  PFN_vkCreateShaderModule CreateShaderModule = nullptr;
  PFN_vkCreateComputePipelines CreateComputePipelines = nullptr;
  PFN_vkCreateBuffer CreateBuffer = nullptr;
  PFN_vkDestroyBuffer DestroyBuffer = nullptr;
  PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
  PFN_vkAllocateMemory AllocateMemory = nullptr;
  PFN_vkFreeMemory FreeMemory = nullptr;
  PFN_vkBindBufferMemory BindBufferMemory = nullptr;
  PFN_vkMapMemory MapMemory = nullptr;
  PFN_vkUnmapMemory UnmapMemory = nullptr;
  PFN_vkFlushMappedMemoryRanges FlushMappedMemoryRanges = nullptr;
  PFN_vkInvalidateMappedMemoryRanges InvalidateMappedMemoryRanges = nullptr;
  PFN_vkGetBufferDeviceAddress GetBufferDeviceAddress = nullptr;
  PFN_vkCreateSwapchainKHR CreateSwapchainKHR = nullptr;
  PFN_vkDestroySwapchainKHR DestroySwapchainKHR = nullptr;
  PFN_vkQueuePresentKHR QueuePresentKHR = nullptr;

  VkBuffer settings_buffer = VK_NULL_HANDLE;
  VkDeviceMemory settings_memory = VK_NULL_HANDLE;
  void* settings_mapped = nullptr;
  bool settings_coherent = true;
  bool fragment_stores_enabled = false;
  uint32_t active_write_slot = 0u;
  uint64_t settings_address = 0u;
  std::mutex buffer_mu;

  // Populated before DeviceData is inserted into device_map; read-only thereafter.
  std::unordered_map<uint32_t, Replacement> replacements;

  std::mutex swapchain_mu;
  std::unordered_map<uint64_t, VkColorSpaceKHR> swapchain_color_spaces;
};

std::shared_mutex& InstanceMapMutex() {
  static auto* m = new std::shared_mutex();
  return *m;
}
std::unordered_map<void*, std::shared_ptr<InstanceData>>& InstanceMap() {
  static auto* m = new std::unordered_map<void*, std::shared_ptr<InstanceData>>();
  return *m;
}
std::shared_mutex& DeviceMapMutex() {
  static auto* m = new std::shared_mutex();
  return *m;
}
std::unordered_map<void*, std::shared_ptr<DeviceData>>& DeviceMap() {
  static auto* m = new std::unordered_map<void*, std::shared_ptr<DeviceData>>();
  return *m;
}

std::shared_ptr<InstanceData> LookupInstance(const void* handle) {
  if (!handle) return nullptr;
  void* key = DispatchKey(handle);
  std::shared_lock<std::shared_mutex> lock(InstanceMapMutex());
  auto it = InstanceMap().find(key);
  return it != InstanceMap().end() ? it->second : nullptr;
}

std::shared_ptr<DeviceData> LookupDevice(const void* handle) {
  if (!handle) return nullptr;
  void* key = DispatchKey(handle);
  std::shared_lock<std::shared_mutex> lock(DeviceMapMutex());
  auto it = DeviceMap().find(key);
  return it != DeviceMap().end() ? it->second : nullptr;
}

uint32_t ComputeAnalysisFlags(const RawSettings& raw, bool fragment_stores_enabled) {
  uint32_t flags = 0u;
  if (raw.hdr_analysis != 0 && fragment_stores_enabled) flags |= 1u;
  if (raw.hdr_analysis_overlay == 1) flags |= 2u;
  else if (raw.hdr_analysis_overlay == 2) flags |= 4u;
  return flags;
}

void ResetAnalysisSlot(AnalysisSlot* slot) {
  *slot = AnalysisSlot{};
}

void FlushSharedBufferLocked(const std::shared_ptr<DeviceData>& dev) {
  if (!dev->settings_coherent && dev->FlushMappedMemoryRanges) {
    VkMappedMemoryRange range = {};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = dev->settings_memory;
    range.offset = 0;
    range.size = VK_WHOLE_SIZE;
    dev->FlushMappedMemoryRanges(dev->device, 1, &range);
  }
}

void InvalidateSharedBufferLocked(const std::shared_ptr<DeviceData>& dev) {
  if (!dev->settings_coherent && dev->InvalidateMappedMemoryRanges) {
    VkMappedMemoryRange range = {};
    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
    range.memory = dev->settings_memory;
    range.offset = 0;
    range.size = VK_WHOLE_SIZE;
    dev->InvalidateMappedMemoryRanges(dev->device, 1, &range);
  }
}

void WriteSettingsToBuffer(const std::shared_ptr<DeviceData>& dev, const LongshotSettings& s, const RawSettings& raw) {
  GlobalState& g = State();
  const uint32_t flags = ComputeAnalysisFlags(raw, dev ? dev->fragment_stores_enabled : false);
  const float heatmap_max = (raw.preset_off != 0) ? 1000.f : ClampFloat(raw.peak_nits, 48.f, 4000.f);
  g.analysis_enabled.store((flags & 1u) != 0u, std::memory_order_release);
  g.analysis_overlay.store(raw.hdr_analysis_overlay, std::memory_order_release);
  g.status_dirty.store(true, std::memory_order_release);

  if (!dev || !dev->settings_mapped) return;
  const std::lock_guard<std::mutex> lock(dev->buffer_mu);
  if (!dev->settings_mapped) return;
  auto* buf = static_cast<SharedGpuBuffer*>(dev->settings_mapped);
  std::memcpy(&buf->settings, &s, sizeof(s));
  buf->control.flags = flags;
  buf->control.heatmap_max_nits = heatmap_max;
  FlushSharedBufferLocked(dev);
}

void TickAnalysisRing(const std::shared_ptr<DeviceData>& dev, bool force_read_current = false) {
  if (!dev || !dev->settings_mapped) return;
  GlobalState& g = State();
  if (!g.analysis_enabled.load(std::memory_order_acquire)) return;

  AnalysisSlot snap = {};
  {
    const std::lock_guard<std::mutex> lock(dev->buffer_mu);
    if (!dev->settings_mapped) return;
    auto* buf = static_cast<SharedGpuBuffer*>(dev->settings_mapped);
    InvalidateSharedBufferLocked(dev);

    const uint32_t cur = dev->active_write_slot % 3u;
    const uint32_t prev_idx = (cur + 2u) % 3u;
    uint32_t read_idx = force_read_current ? cur : prev_idx;
    if (force_read_current && buf->slots[read_idx].sample_count == 0u
        && buf->slots[prev_idx].sample_count > 0u) {
      read_idx = prev_idx;
    }
    const uint32_t next_idx = (cur + 1u) % 3u;

    snap = buf->slots[read_idx];
    ResetAnalysisSlot(&buf->slots[read_idx]);
    buf->control.write_slot = next_idx;
    dev->active_write_slot = next_idx;
    FlushSharedBufferLocked(dev);
  }

  if (snap.sample_count > 0u) {
    const double samples = static_cast<double>(snap.sample_count);
    const uint64_t sum64 = (static_cast<uint64_t>(snap.sum_lum_hi) << 32u) | static_cast<uint64_t>(snap.sum_lum_lo);
    const double peak_rgb = static_cast<double>(snap.peak_rgb_x100) / 100.0;
    const double peak_lum = static_cast<double>(snap.peak_lum_x100) / 100.0;
    const double min_lum = (snap.min_lum_x10000 == 0xFFFFFFFFu)
                               ? 0.0
                               : (static_cast<double>(snap.min_lum_x10000) / 10000.0);
    const double avg_lum = static_cast<double>(sum64) / (100.0 * samples);
    const double gamut_total = static_cast<double>(snap.count_bt709 + snap.count_dcip3 + snap.count_bt2020);
    const double gdiv = gamut_total > 0.0 ? gamut_total : 1.0;

    {
      const std::lock_guard<std::mutex> lock(g.analysis_mu);
      auto& a = g.analysis_snapshot;
      a.has_data = true;
      a.peak_rgb_nits = peak_rgb;
      a.peak_lum_nits = peak_lum;
      if (peak_rgb > a.session_peak_rgb_nits) a.session_peak_rgb_nits = peak_rgb;
      if (peak_lum > a.session_peak_lum_nits) a.session_peak_lum_nits = peak_lum;
      a.avg_lum_nits = avg_lum;
      a.min_lum_nits = min_lum;
      a.bt709_pct = (static_cast<double>(snap.count_bt709) * 100.0) / gdiv;
      a.dcip3_pct = (static_cast<double>(snap.count_dcip3) * 100.0) / gdiv;
      a.bt2020_pct = (static_cast<double>(snap.count_bt2020) * 100.0) / gdiv;
      a.above_sdr_pct = (static_cast<double>(snap.count_above_sdr) * 100.0) / samples;
      a.clipped_pct = (static_cast<double>(snap.count_clipped) * 100.0) / samples;
      a.sample_count = snap.sample_count;
      for (size_t i = 0; i < 16; ++i) {
        a.hist_pct[i] = (static_cast<double>(snap.hist[i]) * 100.0) / samples;
      }
    }
    g.status_dirty.store(true, std::memory_order_release);
  }
}

void PatchSpecConstants(std::vector<uint32_t>& code, uint64_t address) {
  std::unordered_map<uint32_t, uint32_t> spec_id_of_result;
  for (size_t at = 5u; at < code.size() && (code[at] >> 16u) != 0u; at += code[at] >> 16u) {
    const bool is_spec_id_decoration =
        (code[at] & 0xFFFFu) == 71u && (code[at] >> 16u) >= 4u && code[at + 2u] == 1u;
    if (is_spec_id_decoration) {
      spec_id_of_result[code[at + 1u]] = code[at + 3u];
    }
  }
  for (size_t at = 5u; at < code.size() && (code[at] >> 16u) != 0u; at += code[at] >> 16u) {
    const bool is_32bit_spec_const = (code[at] & 0xFFFFu) == 50u && (code[at] >> 16u) == 4u;
    if (!is_32bit_spec_const) continue;
    auto it = spec_id_of_result.find(code[at + 2u]);
    if (it == spec_id_of_result.end()) continue;
    if (it->second == 112u) {
      code[at + 3u] = static_cast<uint32_t>(address);
    } else if (it->second == 113u) {
      code[at + 3u] = static_cast<uint32_t>(address >> 32u);
    }
  }
}

uint32_t ChooseMemoryType(const VkPhysicalDeviceMemoryProperties& props, uint32_t type_bits, bool* coherent_out) {
  const VkMemoryPropertyFlags host_vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
  const VkMemoryPropertyFlags host_coh = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  const VkMemoryPropertyFlags host_dev = host_coh | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

  for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
    if ((type_bits & (1u << i)) != 0u && (props.memoryTypes[i].propertyFlags & host_dev) == host_dev) {
      *coherent_out = true;
      return i;
    }
  }
  for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
    if ((type_bits & (1u << i)) != 0u && (props.memoryTypes[i].propertyFlags & host_coh) == host_coh) {
      *coherent_out = true;
      return i;
    }
  }
  for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
    if ((type_bits & (1u << i)) != 0u && (props.memoryTypes[i].propertyFlags & host_vis) == host_vis) {
      *coherent_out = false;
      return i;
    }
  }
  return UINT32_MAX;
}

bool InitSettingsBuffer(const std::shared_ptr<InstanceData>& inst, VkPhysicalDevice physical_device,
                        const std::shared_ptr<DeviceData>& dev) {
  if (!dev->CreateBuffer || !dev->GetBufferMemoryRequirements || !dev->AllocateMemory
      || !dev->BindBufferMemory || !dev->MapMemory || !dev->GetBufferDeviceAddress) {
    LogLine("ERROR", "missing device memory/BDA functions; nothing replaced");
    return false;
  }

  VkBufferCreateInfo bci = {};
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = sizeof(SharedGpuBuffer);
  bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
              | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

  if (dev->CreateBuffer(dev->device, &bci, nullptr, &dev->settings_buffer) != VK_SUCCESS) {
    LogLine("ERROR", "vkCreateBuffer for settings failed; nothing replaced");
    return false;
  }

  VkMemoryRequirements mem_req = {};
  dev->GetBufferMemoryRequirements(dev->device, dev->settings_buffer, &mem_req);

  VkPhysicalDeviceMemoryProperties mem_props = {};
  inst->GetPhysicalDeviceMemoryProperties(physical_device, &mem_props);

  bool coherent = true;
  const uint32_t mem_type = ChooseMemoryType(mem_props, mem_req.memoryTypeBits, &coherent);
  if (mem_type == UINT32_MAX) {
    LogLine("ERROR", "no host-visible memory type for settings buffer; nothing replaced");
    dev->DestroyBuffer(dev->device, dev->settings_buffer, nullptr);
    dev->settings_buffer = VK_NULL_HANDLE;
    return false;
  }

  VkMemoryAllocateFlagsInfo flags_info = {};
  flags_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
  flags_info.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

  VkMemoryAllocateInfo mai = {};
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.pNext = &flags_info;
  mai.allocationSize = mem_req.size;
  mai.memoryTypeIndex = mem_type;

  if (dev->AllocateMemory(dev->device, &mai, nullptr, &dev->settings_memory) != VK_SUCCESS) {
    LogLine("ERROR", "vkAllocateMemory for settings buffer failed; nothing replaced");
    dev->DestroyBuffer(dev->device, dev->settings_buffer, nullptr);
    dev->settings_buffer = VK_NULL_HANDLE;
    return false;
  }

  if (dev->BindBufferMemory(dev->device, dev->settings_buffer, dev->settings_memory, 0) != VK_SUCCESS
      || dev->MapMemory(dev->device, dev->settings_memory, 0, sizeof(SharedGpuBuffer), 0, &dev->settings_mapped) != VK_SUCCESS) {
    LogLine("ERROR", "bind/map settings buffer failed; nothing replaced");
    dev->FreeMemory(dev->device, dev->settings_memory, nullptr);
    dev->DestroyBuffer(dev->device, dev->settings_buffer, nullptr);
    dev->settings_memory = VK_NULL_HANDLE;
    dev->settings_buffer = VK_NULL_HANDLE;
    dev->settings_mapped = nullptr;
    return false;
  }

  dev->settings_coherent = coherent;
  auto* buf = static_cast<SharedGpuBuffer*>(dev->settings_mapped);
  *buf = SharedGpuBuffer{};
  for (size_t i = 0; i < 3; ++i) {
    ResetAnalysisSlot(&buf->slots[i]);
  }
  buf->control.write_slot = 0u;
  dev->active_write_slot = 0u;
  FlushSharedBufferLocked(dev);

  VkBufferDeviceAddressInfo bdai = {};
  bdai.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
  bdai.buffer = dev->settings_buffer;
  dev->settings_address = dev->GetBufferDeviceAddress(dev->device, &bdai);
  if (dev->settings_address == 0u) {
    LogLine("ERROR", "vkGetBufferDeviceAddress returned 0; nothing replaced");
    dev->UnmapMemory(dev->device, dev->settings_memory);
    dev->FreeMemory(dev->device, dev->settings_memory, nullptr);
    dev->DestroyBuffer(dev->device, dev->settings_buffer, nullptr);
    dev->settings_mapped = nullptr;
    dev->settings_memory = VK_NULL_HANDLE;
    dev->settings_buffer = VK_NULL_HANDLE;
    return false;
  }
  return true;
}

void UpdateHdrOutputFromSwapchains(const std::shared_ptr<DeviceData>& dev) {
  bool any_hdr = false;
  VkColorSpaceKHR chosen_cs = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  {
    const std::lock_guard<std::mutex> lock(dev->swapchain_mu);
    for (const auto& [sc, cs] : dev->swapchain_color_spaces) {
      if (cs == VK_COLOR_SPACE_HDR10_ST2084_EXT) {
        any_hdr = true;
        chosen_cs = cs;
        break;
      }
      if (cs == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) {
        any_hdr = true;
        chosen_cs = cs;
      }
    }
  }
  GlobalState& g = State();
  const bool prev = g.hdr_output.exchange(any_hdr, std::memory_order_relaxed);
  const VkColorSpaceKHR prev_cs = g.active_color_space.exchange(chosen_cs, std::memory_order_relaxed);
  if (prev != any_hdr || prev_cs != chosen_cs) {
    g.status_dirty.store(true, std::memory_order_release);
  }
}

// ---------------------------------------------------------------------------
// Intercepted Vulkan commands
// ---------------------------------------------------------------------------
VkResult VKAPI_CALL renodx_CreateInstance(const VkInstanceCreateInfo* pCreateInfo,
                                          const VkAllocationCallbacks* pAllocator,
                                          VkInstance* pInstance) {
  if (!pCreateInfo || !pInstance) return VK_ERROR_INITIALIZATION_FAILED;
  auto* layer_info = const_cast<VkLayerInstanceCreateInfo*>(
      reinterpret_cast<const VkLayerInstanceCreateInfo*>(pCreateInfo->pNext));
  while (layer_info && (layer_info->sType != VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO
                        || layer_info->function != VK_LAYER_LINK_INFO)) {
    layer_info = const_cast<VkLayerInstanceCreateInfo*>(
        reinterpret_cast<const VkLayerInstanceCreateInfo*>(layer_info->pNext));
  }
  if (!layer_info || !layer_info->u.pLayerInfo) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  PFN_vkGetInstanceProcAddr next_gipa = layer_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
  layer_info->u.pLayerInfo = layer_info->u.pLayerInfo->pNext;

  auto next_create = reinterpret_cast<PFN_vkCreateInstance>(next_gipa(VK_NULL_HANDLE, "vkCreateInstance"));
  if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;
  const VkResult res = next_create(pCreateInfo, pAllocator, pInstance);
  if (res != VK_SUCCESS) return res;

  auto inst = std::make_shared<InstanceData>();
  inst->next_gipa = next_gipa;
  inst->api_version = (pCreateInfo->pApplicationInfo && pCreateInfo->pApplicationInfo->apiVersion != 0u)
                          ? pCreateInfo->pApplicationInfo->apiVersion
                          : VK_API_VERSION_1_0;
  inst->DestroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(next_gipa(*pInstance, "vkDestroyInstance"));
  inst->GetPhysicalDeviceMemoryProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
      next_gipa(*pInstance, "vkGetPhysicalDeviceMemoryProperties"));
  inst->GetPhysicalDeviceFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
      next_gipa(*pInstance, "vkGetPhysicalDeviceFeatures2"));
  if (!inst->GetPhysicalDeviceFeatures2) {
    inst->GetPhysicalDeviceFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        next_gipa(*pInstance, "vkGetPhysicalDeviceFeatures2KHR"));
  }
  inst->GetPhysicalDeviceProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
      next_gipa(*pInstance, "vkGetPhysicalDeviceProperties"));

  void* key = DispatchKey(*pInstance);
  {
    std::unique_lock<std::shared_mutex> lock(InstanceMapMutex());
    InstanceMap()[key] = std::move(inst);
  }
  return res;
}

void VKAPI_CALL renodx_DestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
  std::shared_ptr<InstanceData> inst;
  if (instance) {
    void* key = DispatchKey(instance);
    std::unique_lock<std::shared_mutex> lock(InstanceMapMutex());
    auto it = InstanceMap().find(key);
    if (it != InstanceMap().end()) {
      inst = std::move(it->second);
      InstanceMap().erase(it);
    }
  }
  if (inst && inst->DestroyInstance) {
    inst->DestroyInstance(instance, pAllocator);
  }
}

VkResult VKAPI_CALL renodx_CreateDevice(VkPhysicalDevice physicalDevice,
                                        const VkDeviceCreateInfo* pCreateInfo,
                                        const VkAllocationCallbacks* pAllocator,
                                        VkDevice* pDevice) {
  if (!physicalDevice || !pCreateInfo || !pDevice) return VK_ERROR_INITIALIZATION_FAILED;
  auto* layer_info = const_cast<VkLayerDeviceCreateInfo*>(
      reinterpret_cast<const VkLayerDeviceCreateInfo*>(pCreateInfo->pNext));
  while (layer_info && (layer_info->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO
                        || layer_info->function != VK_LAYER_LINK_INFO)) {
    layer_info = const_cast<VkLayerDeviceCreateInfo*>(
        reinterpret_cast<const VkLayerDeviceCreateInfo*>(layer_info->pNext));
  }
  if (!layer_info || !layer_info->u.pLayerInfo) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  PFN_vkGetInstanceProcAddr next_gipa = layer_info->u.pLayerInfo->pfnNextGetInstanceProcAddr;
  PFN_vkGetDeviceProcAddr next_gdpa = layer_info->u.pLayerInfo->pfnNextGetDeviceProcAddr;
  layer_info->u.pLayerInfo = layer_info->u.pLayerInfo->pNext;

  auto inst = LookupInstance(physicalDevice);
  if (!inst) {
    auto next_create = reinterpret_cast<PFN_vkCreateDevice>(next_gipa(VK_NULL_HANDLE, "vkCreateDevice"));
    return next_create ? next_create(physicalDevice, pCreateInfo, pAllocator, pDevice) : VK_ERROR_INITIALIZATION_FAILED;
  }

  EnsurePathsInitialized();

  // Check GPU name for logs & status.
  if (inst->GetPhysicalDeviceProperties) {
    VkPhysicalDeviceProperties props = {};
    inst->GetPhysicalDeviceProperties(physicalDevice, &props);
    GlobalState& g = State();
    const std::lock_guard<std::mutex> lock(g.gpu_name_mu);
    g.gpu_name = props.deviceName;
  }

  // BDA and fragmentStoresAndAtomics feature safety check.
  bool has_vk12_struct = false;
  bool has_bda_struct = false;
  bool caller_bda_enabled = false;
  const VkPhysicalDeviceFeatures2* caller_features2 = nullptr;
  for (const auto* node = reinterpret_cast<const VkBaseInStructure*>(pCreateInfo->pNext);
       node != nullptr; node = node->pNext) {
    if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
      has_vk12_struct = true;
      const auto* f12 = reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(node);
      if (f12->bufferDeviceAddress == VK_TRUE) caller_bda_enabled = true;
    } else if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES) {
      has_bda_struct = true;
      const auto* bda = reinterpret_cast<const VkPhysicalDeviceBufferDeviceAddressFeatures*>(node);
      if (bda->bufferDeviceAddress == VK_TRUE) caller_bda_enabled = true;
    } else if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
      caller_features2 = reinterpret_cast<const VkPhysicalDeviceFeatures2*>(node);
    }
  }

  bool frag_stores_enabled = false;
  if (pCreateInfo->pEnabledFeatures != nullptr) {
    frag_stores_enabled = (pCreateInfo->pEnabledFeatures->fragmentStoresAndAtomics == VK_TRUE);
  } else if (caller_features2 != nullptr) {
    frag_stores_enabled = (caller_features2->features.fragmentStoresAndAtomics == VK_TRUE);
  }

  VkDeviceCreateInfo modified_ci = *pCreateInfo;
  VkPhysicalDeviceVulkan12Features inject12 = {};
  VkPhysicalDeviceFeatures inject_feats = {};
  const bool need_bda_check = !has_vk12_struct && !has_bda_struct;
  const bool need_frag_check = (pCreateInfo->pEnabledFeatures == nullptr && caller_features2 == nullptr);
  if ((need_bda_check || need_frag_check) && inst->GetPhysicalDeviceFeatures2) {
    VkPhysicalDeviceVulkan12Features avail12 = {};
    avail12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceFeatures2 avail2 = {};
    avail2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    if (inst->api_version >= VK_API_VERSION_1_2) {
      avail2.pNext = &avail12;
    }
    inst->GetPhysicalDeviceFeatures2(physicalDevice, &avail2);
    if (need_bda_check && inst->api_version >= VK_API_VERSION_1_2) {
      if (avail12.bufferDeviceAddress == VK_TRUE) {
        inject12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        inject12.pNext = const_cast<void*>(modified_ci.pNext);
        inject12.bufferDeviceAddress = VK_TRUE;
        modified_ci.pNext = &inject12;
        LogLine("INFO", "injected VkPhysicalDeviceVulkan12Features.bufferDeviceAddress=VK_TRUE");
      } else {
        LogLine("WARN", "device does not report bufferDeviceAddress support; shaders will not be replaced");
      }
    }
    if (need_frag_check) {
      if (avail2.features.fragmentStoresAndAtomics == VK_TRUE) {
        inject_feats.fragmentStoresAndAtomics = VK_TRUE;
        modified_ci.pEnabledFeatures = &inject_feats;
        frag_stores_enabled = true;
        LogLine("INFO", "injected VkPhysicalDeviceFeatures.fragmentStoresAndAtomics=VK_TRUE");
      } else {
        LogLine("WARN", "device does not report fragmentStoresAndAtomics; HDR analysis metrics disabled");
      }
    }
  }
  if (!need_bda_check && !caller_bda_enabled) {
    LogLine("WARN", "application chained Vulkan12/BDA features with bufferDeviceAddress=VK_FALSE");
  }
  if (!need_frag_check && !frag_stores_enabled) {
    LogLine("WARN", "application disabled fragmentStoresAndAtomics; HDR analysis metrics disabled");
  }

  auto next_create = reinterpret_cast<PFN_vkCreateDevice>(next_gipa(VK_NULL_HANDLE, "vkCreateDevice"));
  if (!next_create) return VK_ERROR_INITIALIZATION_FAILED;
  const VkResult res = next_create(physicalDevice, &modified_ci, pAllocator, pDevice);
  if (res != VK_SUCCESS) return res;

  auto dev = std::make_shared<DeviceData>();
  dev->device = *pDevice;
  dev->next_gdpa = next_gdpa;
  dev->fragment_stores_enabled = frag_stores_enabled;
  dev->DestroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(next_gdpa(*pDevice, "vkDestroyDevice"));
  dev->CreateShaderModule = reinterpret_cast<PFN_vkCreateShaderModule>(next_gdpa(*pDevice, "vkCreateShaderModule"));
  dev->CreateComputePipelines = reinterpret_cast<PFN_vkCreateComputePipelines>(next_gdpa(*pDevice, "vkCreateComputePipelines"));
  dev->CreateBuffer = reinterpret_cast<PFN_vkCreateBuffer>(next_gdpa(*pDevice, "vkCreateBuffer"));
  dev->DestroyBuffer = reinterpret_cast<PFN_vkDestroyBuffer>(next_gdpa(*pDevice, "vkDestroyBuffer"));
  dev->GetBufferMemoryRequirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(
      next_gdpa(*pDevice, "vkGetBufferMemoryRequirements"));
  dev->AllocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(next_gdpa(*pDevice, "vkAllocateMemory"));
  dev->FreeMemory = reinterpret_cast<PFN_vkFreeMemory>(next_gdpa(*pDevice, "vkFreeMemory"));
  dev->BindBufferMemory = reinterpret_cast<PFN_vkBindBufferMemory>(next_gdpa(*pDevice, "vkBindBufferMemory"));
  dev->MapMemory = reinterpret_cast<PFN_vkMapMemory>(next_gdpa(*pDevice, "vkMapMemory"));
  dev->UnmapMemory = reinterpret_cast<PFN_vkUnmapMemory>(next_gdpa(*pDevice, "vkUnmapMemory"));
  dev->FlushMappedMemoryRanges = reinterpret_cast<PFN_vkFlushMappedMemoryRanges>(
      next_gdpa(*pDevice, "vkFlushMappedMemoryRanges"));
  dev->InvalidateMappedMemoryRanges = reinterpret_cast<PFN_vkInvalidateMappedMemoryRanges>(
      next_gdpa(*pDevice, "vkInvalidateMappedMemoryRanges"));
  dev->GetBufferDeviceAddress = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(
      next_gdpa(*pDevice, "vkGetBufferDeviceAddress"));
  if (!dev->GetBufferDeviceAddress) {
    dev->GetBufferDeviceAddress = reinterpret_cast<PFN_vkGetBufferDeviceAddress>(
        next_gdpa(*pDevice, "vkGetBufferDeviceAddressKHR"));
  }
  dev->CreateSwapchainKHR = reinterpret_cast<PFN_vkCreateSwapchainKHR>(next_gdpa(*pDevice, "vkCreateSwapchainKHR"));
  dev->DestroySwapchainKHR = reinterpret_cast<PFN_vkDestroySwapchainKHR>(next_gdpa(*pDevice, "vkDestroySwapchainKHR"));
  dev->QueuePresentKHR = reinterpret_cast<PFN_vkQueuePresentKHR>(next_gdpa(*pDevice, "vkQueuePresentKHR"));

  GlobalState& g = State();
  g.layer_active.store(true, std::memory_order_relaxed);
  {
    const std::lock_guard<std::mutex> lock(g.status_mu);
    g.role_status = {};
  }
  {
    const std::lock_guard<std::mutex> lock(g.analysis_mu);
    g.analysis_snapshot = {};
  }
  {
    const std::lock_guard<std::mutex> lock(g.dynamic_mu);
    g.dynamic_reported.clear();
  }
  g.identifiers_reported.clear();

  InitDumpOnDeviceCreate();

  LongshotSettings initial_settings = {};
  RawSettings initial_raw = {};
  ReloadIniIfChanged(true, &initial_settings, &initial_raw);
  ReadLongshotHdrConfig(true);

  if (InitSettingsBuffer(inst, physicalDevice, dev)) {
    WriteSettingsToBuffer(dev, initial_settings, initial_raw);
    g.settings_address.store(dev->settings_address, std::memory_order_release);

    for (const auto& [hash, spv] : std::initializer_list<std::pair<uint32_t, std::span<const uint8_t>>>{
             __CUSTOM_SHADER_ENTRIES}) {
      auto& repl = dev->replacements[hash];
      repl.code.resize(spv.size() / sizeof(uint32_t));
      std::memcpy(repl.code.data(), spv.data(), spv.size());
      PatchSpecConstants(repl.code, dev->settings_address);
    }
    g.embedded_count.store(dev->replacements.size(), std::memory_order_relaxed);

    std::string gpu_label;
    {
      const std::lock_guard<std::mutex> lock(g.gpu_name_mu);
      gpu_label = g.gpu_name;
    }
    LogFmt("INFO", "GPU: %s", gpu_label.c_str());
    LogFmt("INFO", "%zu programs (+ universal SPIR-V fallback), settings+analysis at 0x%llX (%s, frag_atomics=%s)",
           dev->replacements.size(),
           static_cast<unsigned long long>(dev->settings_address),
           dev->settings_coherent ? "coherent" : "non-coherent",
           dev->fragment_stores_enabled ? "on" : "off");
  } else {
    g.settings_address.store(0u, std::memory_order_release);
  }

  void* key = DispatchKey(*pDevice);
  {
    std::unique_lock<std::shared_mutex> lock(DeviceMapMutex());
    DeviceMap()[key] = dev;
  }

  WriteStatusFiles(true);
  return res;
}

void VKAPI_CALL renodx_DestroyDevice(VkDevice device, const VkAllocationCallbacks* pAllocator) {
  std::shared_ptr<DeviceData> dev;
  if (device) {
    void* key = DispatchKey(device);
    std::unique_lock<std::shared_mutex> lock(DeviceMapMutex());
    auto it = DeviceMap().find(key);
    if (it != DeviceMap().end()) {
      dev = std::move(it->second);
      DeviceMap().erase(it);
    }
  }
  if (!dev) return;

  // Flush any pending analysis slot before tearing down the mapped buffer.
  TickAnalysisRing(dev, true);

  GlobalState& g = State();
  g.settings_address.store(0u, std::memory_order_release);
  g.layer_active.store(false, std::memory_order_relaxed);
  g.hdr_output.store(false, std::memory_order_relaxed);
  g.active_color_space.store(VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, std::memory_order_relaxed);
  {
    const std::lock_guard<std::mutex> lock(g.dump_mu);
    g.dump_active.store(false, std::memory_order_relaxed);
    g.dump_one_shot_session.store(false, std::memory_order_relaxed);
    g.dumped_count.store(0u, std::memory_order_relaxed);
    g.dumped.clear();
    g.dump_folder.clear();
  }
  WriteStatusFiles(true);

  {
    const std::lock_guard<std::mutex> lock(dev->buffer_mu);
    if (dev->settings_mapped && dev->UnmapMemory) {
      dev->UnmapMemory(dev->device, dev->settings_memory);
      dev->settings_mapped = nullptr;
    }
    if (dev->settings_buffer != VK_NULL_HANDLE && dev->DestroyBuffer) {
      dev->DestroyBuffer(dev->device, dev->settings_buffer, nullptr);
      dev->settings_buffer = VK_NULL_HANDLE;
    }
    if (dev->settings_memory != VK_NULL_HANDLE && dev->FreeMemory) {
      dev->FreeMemory(dev->device, dev->settings_memory, nullptr);
      dev->settings_memory = VK_NULL_HANDLE;
    }
  }

  LogLine("INFO", "device destroyed");
  if (dev->DestroyDevice) {
    dev->DestroyDevice(device, pAllocator);
  }
}

VkResult VKAPI_CALL renodx_CreateShaderModule(VkDevice device,
                                              const VkShaderModuleCreateInfo* pCreateInfo,
                                              const VkAllocationCallbacks* pAllocator,
                                              VkShaderModule* pShaderModule) {
  auto dev = LookupDevice(device);
  if (!dev || !dev->CreateShaderModule) return VK_ERROR_INITIALIZATION_FAILED;

  if (dev->settings_address != 0u && pCreateInfo != nullptr && pCreateInfo->pCode != nullptr
      && pCreateInfo->codeSize >= 20u && (pCreateInfo->codeSize % sizeof(uint32_t)) == 0u) {
    const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(
        reinterpret_cast<const uint8_t*>(pCreateInfo->pCode), pCreateInfo->codeSize);
    const std::span<const uint32_t> code_span(pCreateInfo->pCode, pCreateInfo->codeSize / sizeof(uint32_t));

    // Fast path: known CRC32 key embedded in this layer.
    auto it = dev->replacements.find(shader_hash);
    if (it != dev->replacements.end()) {
      if (!it->second.reported.test_and_set()) {
        LogFmt("INFO", "replaced 0x%08X", shader_hash);
      }
      RecordRoleStatus(zelda_longshot_spirv::RoleForKnownHash(shader_hash), RoleMethod::kExactHash,
                       shader_hash, shader_hash);
      VkShaderModuleCreateInfo replaced_info = *pCreateInfo;
      replaced_info.pCode = it->second.code.data();
      replaced_info.codeSize = it->second.code.size() * sizeof(uint32_t);
      return dev->CreateShaderModule(device, &replaced_info, pAllocator, pShaderModule);
    }

    // Universal fallback: match by SPIR-V signature and reuse embedded replacement,
    // patch aa_prepare / reconstruction in memory, or skip native wide-gamut passes.
    const auto match = zelda_longshot_spirv::AnalyzeAndMatch(code_span);
    if (match.kind == zelda_longshot_spirv::MatchKind::kAlreadyWideGamut) {
      if (ShouldReportDynamic(shader_hash)) {
        LogFmt("INFO", "skipped 0x%08X (%s)", shader_hash, match.label);
      }
      RecordRoleStatus(match.role, RoleMethod::kSkippedWideGamut, shader_hash);
      return dev->CreateShaderModule(device, pCreateInfo, pAllocator, pShaderModule);
    }
    if (match.kind == zelda_longshot_spirv::MatchKind::kStaticReplacement) {
      auto target = dev->replacements.find(match.replacement_key);
      if (target != dev->replacements.end()) {
        if (ShouldReportDynamic(shader_hash)) {
          LogFmt("INFO", "replaced 0x%08X as 0x%08X (%s)", shader_hash, match.replacement_key, match.label);
        }
        RecordRoleStatus(match.role, RoleMethod::kUniversalMatch, shader_hash, match.replacement_key);
        VkShaderModuleCreateInfo replaced_info = *pCreateInfo;
        replaced_info.pCode = target->second.code.data();
        replaced_info.codeSize = target->second.code.size() * sizeof(uint32_t);
        return dev->CreateShaderModule(device, &replaced_info, pAllocator, pShaderModule);
      }
    } else if (match.kind == zelda_longshot_spirv::MatchKind::kPatchTo2020
               || match.kind == zelda_longshot_spirv::MatchKind::kPatchTo709) {
      const bool to_2020 = (match.kind == zelda_longshot_spirv::MatchKind::kPatchTo2020);
      uint32_t converted = 0u;
      const std::vector<uint32_t> patched =
          zelda_longshot_spirv::PatchSpirvInMemory(code_span, to_2020, dev->settings_address, &converted);
      if (!patched.empty()) {
        if (ShouldReportDynamic(shader_hash)) {
          LogFmt("INFO", "patched 0x%08X in memory (%s, %u %s)",
                 shader_hash, match.label, converted, to_2020 ? "fetches" : "stores");
        }
        RecordRoleStatus(match.role, RoleMethod::kMemoryPatched, shader_hash, 0u, converted);
        VkShaderModuleCreateInfo replaced_info = *pCreateInfo;
        replaced_info.pCode = patched.data();
        replaced_info.codeSize = patched.size() * sizeof(uint32_t);
        return dev->CreateShaderModule(device, &replaced_info, pAllocator, pShaderModule);
      }
      if (ShouldReportDynamic(shader_hash)) {
        LogFmt("WARN", "failed to patch 0x%08X in memory (%s); leaving original", shader_hash, match.label);
      }
    }

    if (State().dump_active.load(std::memory_order_relaxed)) {
      DumpShader(shader_hash, *pCreateInfo);
    }
  }
  return dev->CreateShaderModule(device, pCreateInfo, pAllocator, pShaderModule);
}

VkResult VKAPI_CALL renodx_CreateComputePipelines(VkDevice device,
                                                  VkPipelineCache pipelineCache,
                                                  uint32_t createInfoCount,
                                                  const VkComputePipelineCreateInfo* pCreateInfos,
                                                  const VkAllocationCallbacks* pAllocator,
                                                  VkPipeline* pPipelines) {
  auto dev = LookupDevice(device);
  if (!dev || !dev->CreateComputePipelines) return VK_ERROR_INITIALIZATION_FAILED;

  const std::span<const VkComputePipelineCreateInfo> infos(pCreateInfos, createInfoCount);
  const bool all_by_identifier = !infos.empty() && std::all_of(infos.begin(), infos.end(), [](const auto& info) {
    if ((info.flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) == 0u
        || info.stage.module != VK_NULL_HANDLE) {
      return false;
    }
    for (const auto* next = reinterpret_cast<const VkBaseInStructure*>(info.stage.pNext);
         next != nullptr; next = next->pNext) {
      if (next->sType == VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT) {
        return true;
      }
    }
    return false;
  });

  if (!all_by_identifier) {
    return dev->CreateComputePipelines(device, pipelineCache, createInfoCount, pCreateInfos, pAllocator, pPipelines);
  }
  if (!State().identifiers_reported.test_and_set()) {
    LogLine("INFO", "compute pipelines asked by module identifier are made from their code");
  }
  std::fill_n(pPipelines, createInfoCount, VK_NULL_HANDLE);
  return VK_PIPELINE_COMPILE_REQUIRED;
}

VkResult VKAPI_CALL renodx_CreateSwapchainKHR(VkDevice device,
                                              const VkSwapchainCreateInfoKHR* pCreateInfo,
                                              const VkAllocationCallbacks* pAllocator,
                                              VkSwapchainKHR* pSwapchain) {
  auto dev = LookupDevice(device);
  if (!dev || !dev->CreateSwapchainKHR) return VK_ERROR_INITIALIZATION_FAILED;
  const VkResult res = dev->CreateSwapchainKHR(device, pCreateInfo, pAllocator, pSwapchain);
  if (res == VK_SUCCESS && pCreateInfo && pSwapchain) {
    {
      const std::lock_guard<std::mutex> lock(dev->swapchain_mu);
      dev->swapchain_color_spaces[reinterpret_cast<uint64_t>(*pSwapchain)] = pCreateInfo->imageColorSpace;
    }
    UpdateHdrOutputFromSwapchains(dev);
    LogFmt("INFO", "swapchain created: format=%d colorSpace=%d (%s)",
           static_cast<int>(pCreateInfo->imageFormat),
           static_cast<int>(pCreateInfo->imageColorSpace),
           State().hdr_output.load(std::memory_order_relaxed) ? "HDR" : "SDR");
    WriteStatusFiles(true);
  }
  return res;
}

void VKAPI_CALL renodx_DestroySwapchainKHR(VkDevice device,
                                           VkSwapchainKHR swapchain,
                                           const VkAllocationCallbacks* pAllocator) {
  auto dev = LookupDevice(device);
  if (!dev) return;
  if (swapchain != VK_NULL_HANDLE) {
    const std::lock_guard<std::mutex> lock(dev->swapchain_mu);
    dev->swapchain_color_spaces.erase(reinterpret_cast<uint64_t>(swapchain));
  }
  UpdateHdrOutputFromSwapchains(dev);
  WriteStatusFiles(true);
  if (dev->DestroySwapchainKHR) {
    dev->DestroySwapchainKHR(device, swapchain, pAllocator);
  }
}

VkResult VKAPI_CALL renodx_QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
  auto dev = LookupDevice(queue);
  if (!dev || !dev->QueuePresentKHR) return VK_ERROR_INITIALIZATION_FAILED;

  GlobalState& g = State();
  const auto now = std::chrono::steady_clock::now();
  bool need_150ms = false;
  bool need_250ms = false;
  bool need_2s = false;
  {
    const std::lock_guard<std::mutex> lock(g.present_mu);
    if (g.last_analysis_150ms.time_since_epoch().count() == 0
        || (now - g.last_analysis_150ms) >= std::chrono::milliseconds(150)) {
      g.last_analysis_150ms = now;
      need_150ms = true;
    }
    if (g.last_poll_250ms.time_since_epoch().count() == 0
        || (now - g.last_poll_250ms) >= std::chrono::milliseconds(250)) {
      g.last_poll_250ms = now;
      need_250ms = true;
    }
    if (g.last_hdr_read_2s.time_since_epoch().count() == 0
        || (now - g.last_hdr_read_2s) >= std::chrono::seconds(2)) {
      g.last_hdr_read_2s = now;
      need_2s = true;
    }
  }

  if (need_150ms) {
    const std::string reset_flag = JoinPath(g.config_dir, "renodx-hdr-reset-peak.flag");
    if (FileExists(reset_flag)) {
      unlink(reset_flag.c_str());
      {
        const std::lock_guard<std::mutex> lock(g.analysis_mu);
        g.analysis_snapshot.session_peak_rgb_nits = 0.0;
        g.analysis_snapshot.session_peak_lum_nits = 0.0;
      }
      LogLine("INFO", "HDR analysis session peak reset");
      g.status_dirty.store(true, std::memory_order_release);
    }
    TickAnalysisRing(dev, false);
    WriteStatusFiles(false);
  }

  if (need_250ms) {
    LongshotSettings updated = {};
    RawSettings updated_raw = {};
    if (ReloadIniIfChanged(false, &updated, &updated_raw)) {
      WriteSettingsToBuffer(dev, updated, updated_raw);
    }

    const std::string now_flag = JoinPath(g.config_dir, "renodx-dump-now.flag");
    const std::string stop_flag = JoinPath(g.config_dir, "renodx-dump-stop.flag");
    if (FileExists(now_flag)) {
      unlink(now_flag.c_str());
      const std::string once_folder = JoinPath(g.config_dir, "renodx-dump-once");
      if (MakeDirsP(once_folder)) {
        const std::lock_guard<std::mutex> lock(g.dump_mu);
        if (!g.dump_active.load(std::memory_order_relaxed)) {
          g.dumped.clear();
          g.dumped_count.store(0u, std::memory_order_relaxed);
        }
        g.dump_folder = once_folder;
        g.dump_one_shot_session.store(true, std::memory_order_relaxed);
        g.dump_active.store(true, std::memory_order_relaxed);
        LogFmt("INFO", "live shader dump enabled -> %s", once_folder.c_str());
        g.status_dirty.store(true, std::memory_order_release);
      }
    }
    if (FileExists(stop_flag)) {
      unlink(stop_flag.c_str());
      g.dump_active.store(false, std::memory_order_relaxed);
      LogLine("INFO", "shader dump stopped");
      g.status_dirty.store(true, std::memory_order_release);
    }
    WriteStatusFiles(false);
  }

  if (need_2s) {
    ReadLongshotHdrConfig(false);
  }

  return dev->QueuePresentKHR(queue, pPresentInfo);
}

PFN_vkVoidFunction LookupDeviceHook(const std::shared_ptr<DeviceData>& dev, const char* pName) {
  if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_GetDeviceProcAddr);
  }
  if (std::strcmp(pName, "vkDestroyDevice") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_DestroyDevice);
  }
  if (std::strcmp(pName, "vkCreateShaderModule") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateShaderModule);
  }
  if (std::strcmp(pName, "vkCreateComputePipelines") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateComputePipelines);
  }
  if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0) {
    return (dev && dev->next_gdpa && dev->next_gdpa(dev->device, pName) != nullptr)
               ? reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateSwapchainKHR)
               : nullptr;
  }
  if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0) {
    return (dev && dev->next_gdpa && dev->next_gdpa(dev->device, pName) != nullptr)
               ? reinterpret_cast<PFN_vkVoidFunction>(renodx_DestroySwapchainKHR)
               : nullptr;
  }
  if (std::strcmp(pName, "vkQueuePresentKHR") == 0) {
    return (dev && dev->next_gdpa && dev->next_gdpa(dev->device, pName) != nullptr)
               ? reinterpret_cast<PFN_vkVoidFunction>(renodx_QueuePresentKHR)
               : nullptr;
  }
  return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------
// Exported Vulkan Layer entry points (ONLY these 3 symbols are visible)
// ---------------------------------------------------------------------------
extern "C" __attribute__((visibility("default"))) VkResult VKAPI_CALL
renodx_NegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
  if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  if (pVersionStruct->loaderLayerInterfaceVersion > 2u) {
    pVersionStruct->loaderLayerInterfaceVersion = 2u;
  }
  pVersionStruct->pfnGetInstanceProcAddr = renodx_GetInstanceProcAddr;
  pVersionStruct->pfnGetDeviceProcAddr = renodx_GetDeviceProcAddr;
  pVersionStruct->pfnGetPhysicalDeviceProcAddr = nullptr;
  return VK_SUCCESS;
}

extern "C" __attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL
renodx_GetDeviceProcAddr(VkDevice device, const char* pName) {
  if (!pName) return nullptr;
  if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_GetDeviceProcAddr);
  }
  auto dev = LookupDevice(device);
  if (!dev || !dev->next_gdpa) return nullptr;

  if (std::strcmp(pName, "vkDestroyDevice") == 0
      || std::strcmp(pName, "vkCreateShaderModule") == 0
      || std::strcmp(pName, "vkCreateComputePipelines") == 0
      || std::strcmp(pName, "vkCreateSwapchainKHR") == 0
      || std::strcmp(pName, "vkDestroySwapchainKHR") == 0
      || std::strcmp(pName, "vkQueuePresentKHR") == 0) {
    return LookupDeviceHook(dev, pName);
  }
  return dev->next_gdpa(device, pName);
}

extern "C" __attribute__((visibility("default"))) PFN_vkVoidFunction VKAPI_CALL
renodx_GetInstanceProcAddr(VkInstance instance, const char* pName) {
  if (!pName) return nullptr;
  if (std::strcmp(pName, "vkGetInstanceProcAddr") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_GetInstanceProcAddr);
  }
  if (std::strcmp(pName, "vkCreateInstance") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateInstance);
  }
  if (instance == VK_NULL_HANDLE) return nullptr;

  auto inst = LookupInstance(instance);
  if (!inst || !inst->next_gipa) return nullptr;

  if (std::strcmp(pName, "vkDestroyInstance") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_DestroyInstance);
  }
  if (std::strcmp(pName, "vkCreateDevice") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateDevice);
  }
  if (std::strcmp(pName, "vkGetDeviceProcAddr") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_GetDeviceProcAddr);
  }
  if (std::strcmp(pName, "vkDestroyDevice") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_DestroyDevice);
  }
  if (std::strcmp(pName, "vkCreateShaderModule") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateShaderModule);
  }
  if (std::strcmp(pName, "vkCreateComputePipelines") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateComputePipelines);
  }
  if (std::strcmp(pName, "vkCreateSwapchainKHR") == 0) {
    return inst->next_gipa(instance, pName) != nullptr
               ? reinterpret_cast<PFN_vkVoidFunction>(renodx_CreateSwapchainKHR)
               : nullptr;
  }
  if (std::strcmp(pName, "vkDestroySwapchainKHR") == 0) {
    return inst->next_gipa(instance, pName) != nullptr
               ? reinterpret_cast<PFN_vkVoidFunction>(renodx_DestroySwapchainKHR)
               : nullptr;
  }
  if (std::strcmp(pName, "vkQueuePresentKHR") == 0) {
    return inst->next_gipa(instance, pName) != nullptr
               ? reinterpret_cast<PFN_vkVoidFunction>(renodx_QueuePresentKHR)
               : nullptr;
  }
  return inst->next_gipa(instance, pName);
}
