#version 450
#extension GL_EXT_scalar_block_layout : require

// Linux-only HDR output encoder with optional real-time Lilium-style HDR Analysis.
// Matches src/games/zelda-oot-oz/output_0x92D6F81D.frag.slang byte-for-byte in its
// color math, and writes live metrics into the 512-byte BDA SharedGpuBuffer when
// analysis_flags bit 0 is enabled. When analysis_flags == 0, it returns immediately.
#include "../../zelda-oot-oz/shared.h"

layout(set = 0, binding = 1, scalar) uniform fs_cbuf_block_4f
{
    float data[16384];
} c3;

layout(set = 0, binding = 2) uniform sampler2D fs_tex2_20;

layout(location = 0) in vec4 in_attr0;
layout(location = 0) out vec4 frag_color0;

struct AnalysisSlot {
    uint peak_rgb_x100;
    uint peak_lum_x100;
    uint min_lum_x10000;
    uint sum_lum_lo;
    uint sum_lum_hi;
    uint sample_count;
    uint count_bt709;
    uint count_dcip3;
    uint count_bt2020;
    uint count_above_sdr;
    uint count_clipped;
    uint reserved[5];
    uint hist[16];
};

struct SharedGpuBuffer {
    ShaderInjectData inject;            // offset 0   (68 bytes)
    float aa_strength;                  // offset 68  (4 bytes)
    uint analysis_flags;                // offset 72  (4 bytes): bit 0 metrics, bit 1 heatmap, bit 2 gamut CSP
    uint write_slot;                    // offset 76  (4 bytes): 0..2
    float heatmap_max_nits;             // offset 80  (4 bytes)
    uint ctrl_reserved[11];             // offset 84  (44 bytes)
    AnalysisSlot slots[3];              // offset 128 (3 * 128 = 384 bytes; total 512 bytes)
};

SharedGpuBuffer* GetSharedGpuBuffer() {
    return (SharedGpuBuffer*)((uint64_t(RENODX_LONGSHOT_SETTINGS_ADDRESS_HI) << 32u)
                              | uint64_t(RENODX_LONGSHOT_SETTINGS_ADDRESS_LO));
}

uint LuminanceBin(float lum) {
    if (lum <= 0.0005f) return 0u;
    if (lum <= 0.1f) return 1u;
    if (lum <= 1.f) return 2u;
    if (lum <= 10.f) return 3u;
    if (lum <= 50.f) return 4u;
    if (lum <= 100.f) return 5u;
    if (lum <= 203.f) return 6u;
    if (lum <= 300.f) return 7u;
    if (lum <= 400.f) return 8u;
    if (lum <= 600.f) return 9u;
    if (lum <= 800.f) return 10u;
    if (lum <= 1000.f) return 11u;
    if (lum <= 1500.f) return 12u;
    if (lum <= 2000.f) return 13u;
    if (lum <= 4000.f) return 14u;
    return 15u;
}

void main()
{
    float _59 = 1.0 / gl_FragCoord.w;
    precise float _60 = _59 * (in_attr0.x * gl_FragCoord.w);
    precise float _61 = _59 * (in_attr0.y * gl_FragCoord.w);
    vec4 _64 = texture(fs_tex2_20, vec2(_60, _61));
    float _65 = _64.x;
    float _66 = _64.y;
    float _67 = _64.z;
    precise float _72 = _66 * c3.data[77u];
    precise float _76 = _66 * c3.data[73u];
    precise float _80 = _66 * c3.data[81u];
    precise float _108 = fma(_67, c3.data[78u], fma(_65, c3.data[76u], _72)) * 9.9999997473787516355514526367188e-05;
    precise float _110 = fma(_67, c3.data[74u], fma(_65, c3.data[72u], _76)) * 9.9999997473787516355514526367188e-05;
    precise float _112 = fma(_67, c3.data[82u], fma(_65, c3.data[80u], _80)) * 9.9999997473787516355514526367188e-05;
    precise float _126 = log2(uintBitsToFloat(floatBitsToUint(_108) & 2147483647u)) * 0.1593017578125;
    precise float _127 = log2(uintBitsToFloat(floatBitsToUint(_110) & 2147483647u)) * 0.1593017578125;
    float _128 = exp2(_126);
    precise float _129 = log2(uintBitsToFloat(floatBitsToUint(_112) & 2147483647u)) * 0.1593017578125;
    float _130 = exp2(_127);
    float _131 = exp2(_129);
    precise float _148 = fma(_128, 18.8515625, 0.8359375) * (1.0 / fma(_128, 18.6875, 1.0));
    precise float _150 = fma(_130, 18.8515625, 0.8359375) * (1.0 / fma(_130, 18.6875, 1.0));
    precise float _155 = fma(_131, 18.8515625, 0.8359375) * (1.0 / fma(_131, 18.6875, 1.0));
    precise float _165 = log2(uintBitsToFloat(floatBitsToUint(_148) & 2147483647u)) * 78.84375;
    precise float _166 = log2(uintBitsToFloat(floatBitsToUint(_150) & 2147483647u)) * 78.84375;
    precise float _168 = log2(uintBitsToFloat(floatBitsToUint(_155) & 2147483647u)) * 78.84375;
    frag_color0.x = exp2(_166);
    frag_color0.y = exp2(_165);
    frag_color0.z = exp2(_168);
    frag_color0.w = _64.w;

    float3 bt2020_nits = max(float3(_110, _108, _112) * 10000.f, float3(0.f, 0.f, 0.f));

    if (RENODX_GLOBAL_COLOR_SPACE != 0u || RENODX_TONE_MAP_TYPE != RENODX_TONE_MAP_TYPE_VANILLA) {
        float3 custom_bt2020;
        if (RENODX_GLOBAL_COLOR_SPACE == 0u) {
            float3 custom_game_matrix_rgb = float3(
                fma(_67, c3.data[74u], fma(_65, c3.data[72u], _76)),
                fma(_67, c3.data[78u], fma(_65, c3.data[76u], _72)),
                fma(_67, c3.data[82u], fma(_65, c3.data[80u], _80)));
            custom_bt2020 = renodx::math::DivideSafe(
                custom_game_matrix_rgb, c3.data[72u] + c3.data[73u] + c3.data[74u]);
        } else if (RENODX_GLOBAL_COLOR_SPACE == 1u) {
            custom_bt2020 = renodx::color::bt2020::from::BT709(_64.rgb);
        } else {
            custom_bt2020 = mul(renodx::color::XYZ_TO_BT2020_MAT,
                mul(renodx::color::DISPLAYP3_TO_XYZ_MAT, _64.rgb));
        }
        float custom_output_nits = RENODX_TONE_MAP_TYPE == RENODX_TONE_MAP_TYPE_VANILLA
            ? c3.data[72u] + c3.data[73u] + c3.data[74u] : RENODX_GRAPHICS_WHITE_NITS;
        bt2020_nits = max(custom_bt2020, float3(0.f, 0.f, 0.f)) * custom_output_nits;
        frag_color0.rgb = renodx::color::pq::Encode(bt2020_nits / 10000.f);
    }

    SharedGpuBuffer* buf = GetSharedGpuBuffer();
    uint flags = buf->analysis_flags;
    if (flags == 0u) return;

    float max_rgb = max(bt2020_nits.r, max(bt2020_nits.g, bt2020_nits.b));
    float lum = max(dot(bt2020_nits, renodx::color::BT2020_TO_XYZ_MAT[1].rgb), 0.f);
    float peak_ref = max(buf->heatmap_max_nits, 100.f);

    if ((flags & 1u) != 0u) {
        uint s = buf->write_slot;
        if (s > 2u) s = 0u;

        uint max_rgb_u = uint(clamp(round(max_rgb * 100.f), 0.f, 4000000.f));
        uint lum_x100 = uint(clamp(round(lum * 100.f), 0.f, 4000000.f));
        uint lum_x10000 = uint(clamp(round(lum * 10000.f), 0.f, 400000000.f));

        // Check-before-atomic on 100% of pixels to catch 1-pixel specular peaks with minimal contention.
        if (max_rgb_u > buf->slots[s].peak_rgb_x100) {
            InterlockedMax(buf->slots[s].peak_rgb_x100, max_rgb_u);
        }
        if (lum_x100 > buf->slots[s].peak_lum_x100) {
            InterlockedMax(buf->slots[s].peak_lum_x100, lum_x100);
        }
        if (lum_x10000 < buf->slots[s].min_lum_x10000) {
            InterlockedMin(buf->slots[s].min_lum_x10000, lum_x10000);
        }

        // 8x8 grid sampling for FALL, gamut percentages, clipping, and histogram.
        uint px = uint(gl_FragCoord.x);
        uint py = uint(gl_FragCoord.y);
        if (((px & 7u) == 0u) && ((py & 7u) == 0u)) {
            uint prev;
            InterlockedAdd(buf->slots[s].sum_lum_lo, lum_x100, prev);
            if (prev + lum_x100 < prev) {
                InterlockedAdd(buf->slots[s].sum_lum_hi, 1u);
            }
            InterlockedAdd(buf->slots[s].sample_count, 1u);

            float eps = max(lum * 1e-3f, 1e-4f);
            float3 rgb709 = renodx::color::bt709::from::BT2020(bt2020_nits);
            if (min(rgb709.r, min(rgb709.g, rgb709.b)) >= -eps) {
                InterlockedAdd(buf->slots[s].count_bt709, 1u);
            } else {
                float3 rgbP3 = mul(renodx::color::XYZ_TO_DISPLAYP3_MAT,
                    mul(renodx::color::BT2020_TO_XYZ_MAT, bt2020_nits));
                if (min(rgbP3.r, min(rgbP3.g, rgbP3.b)) >= -eps) {
                    InterlockedAdd(buf->slots[s].count_dcip3, 1u);
                } else {
                    InterlockedAdd(buf->slots[s].count_bt2020, 1u);
                }
            }

            float sdr_white = max(RENODX_DIFFUSE_WHITE_NITS, 80.f);
            if (lum > sdr_white) {
                InterlockedAdd(buf->slots[s].count_above_sdr, 1u);
            }
            if (max_rgb >= peak_ref * 0.995f) {
                InterlockedAdd(buf->slots[s].count_clipped, 1u);
            }

            uint bin = LuminanceBin(lum);
            InterlockedAdd(buf->slots[s].hist[bin], 1u);
        }
    }

    if ((flags & 2u) != 0u) {
        // Heatmap Nits overlay (Lilium-style), PQ-encoded around 150 nits.
        float3 ov;
        if (lum > 4000.f || max_rgb > peak_ref * 1.02f) {
            ov = float3(1.f, 0.05f, 0.9f);   // Magenta: clipping / >4000 nits
        } else if (lum <= 0.001f) {
            ov = float3(0.f, 0.f, 0.f);      // Black floor
        } else if (lum <= 203.f) {
            float g = sqrt(clamp(lum / 203.f, 0.f, 1.f));
            ov = float3(g, g, g);            // Grayscale: SDR range (<=203 nits)
        } else if (lum <= 400.f) {
            ov = float3(0.f, 0.85f, 1.f);    // Cyan: 203-400 nits
        } else if (lum <= 600.f) {
            ov = float3(0.15f, 0.9f, 0.35f); // Green: 400-600 nits
        } else if (lum <= 1000.f) {
            ov = float3(1.f, 0.85f, 0.1f);   // Yellow: 600-1000 nits
        } else if (lum <= 2000.f) {
            ov = float3(1.f, 0.45f, 0.05f);  // Orange: 1000-2000 nits
        } else {
            ov = float3(1.f, 0.1f, 0.1f);    // Red: 2000-4000 nits
        }
        frag_color0.rgb = renodx::color::pq::Encode(
            max(renodx::color::bt2020::from::BT709(ov), float3(0.f, 0.f, 0.f)) * (150.f / 10000.f));
    } else if ((flags & 4u) != 0u) {
        // Gamut CSP overlay: BT.709 neutral grayscale, DCI-P3 green, BT.2020 blue/cyan.
        float eps = max(lum * 1e-3f, 1e-4f);
        float3 rgb709 = renodx::color::bt709::from::BT2020(bt2020_nits);
        float3 ov;
        if (min(rgb709.r, min(rgb709.g, rgb709.b)) >= -eps) {
            float g = clamp(sqrt(max(lum, 0.f) / 250.f), 0.05f, 0.85f);
            ov = float3(g, g, g);
        } else {
            float3 rgbP3 = mul(renodx::color::XYZ_TO_DISPLAYP3_MAT,
                mul(renodx::color::BT2020_TO_XYZ_MAT, bt2020_nits));
            if (min(rgbP3.r, min(rgbP3.g, rgbP3.b)) >= -eps) {
                ov = float3(0.1f, 0.95f, 0.25f); // DCI-P3
            } else {
                ov = float3(0.1f, 0.45f, 1.f);   // BT.2020
            }
        }
        frag_color0.rgb = renodx::color::pq::Encode(
            max(renodx::color::bt2020::from::BT709(ov), float3(0.f, 0.f, 0.f)) * (150.f / 10000.f));
    }
}
