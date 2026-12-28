# zelda-oot-longshot

zelda-oot-oz for [Longshot](https://git.magicbean.dev/MagicBeanDev/Longshot), the static recompilation of
The Legend of Zelda: Ocarina of Time for Switch 2. Longshot renders through its own Vulkan renderer, so the
mod's shaders and settings are reused through zelda-oot-oz's `RENODX_ZELDA_LONGSHOT` path; this folder only
holds the Longshot keys and plumbing.

## Requirements

- Longshot v3.0.0-rc.4 to v4.3.1 on Vulkan, with ReShade (add-on support). v3.1.1 keeps its SPIR-V in a shader store
  (`%LOCALAPPDATA%\Longshot\shaders`): its `scripts/validate_spirv.py` reads it, to find the keys of a new version.
- Longshot's **HDR tone mapper on PsychoV35**: it allocates the RGBA16F scene buffer zelda-oot-oz requires, and
  the scene keys below are those of its PsychoV35 output.
- The RenoDX tab warns, from Longshot's `longshot_options.ini`, when HDR is not Native or the HDR tone mapper is not
  PsychoV35. Longshot's paper white, peak brightness and contrast rows have no effect on the replaced programs.

## Programs

| Key | Source |
| --- | --- |
| `0x7530EC65` | zelda-oot-oz scene mapper `0xED732BB7` |
| `0xA3BF5F5E` | zelda-oot-oz gameplay scene mapper `0x09EB4538` (rc.4) |
| `0xF73D6753` | zelda-oot-oz gameplay scene mapper `0x09EB4538` (before rc.4) |
| `0xC749AC23` | zelda-oot-oz HDR output encoder `0x92D6F81D` |
| `0xFDEDE835` | zelda-oot-oz AA `0xA141DF7D` |
| `0x526B5218` | Longshot's AA edge analysis, fetches to BT.2020 (`patch_spirv.py to2020`) |
| `0xB3A6267C` | Longshot's docked reconstruction network, stores back to BT.709 (`patch_spirv.py to709`) |
| `0xF844378F` | Longshot's RGBA16F upscaler output (DLSS), back to BT.709 |
| `0x2C0CE1BC` | as `0x7530EC65`, Longshot v3.1.1 (its translation no longer asks for DenormFlushToZero) |
| `0x126F5FFD` | as `0xF73D6753`, Longshot v3.1.1 (the gameplay scene program, left as the game has it) |
| `0x0B2E4ECA` | as `0xC749AC23`, Longshot v3.1.1 |
| `0xC5A85B16` | as `0xFDEDE835`, Longshot v3.1.1 |
| `0xE8AF6429` | as `0x526B5218`, Longshot v3.1.1's edge analysis (rewritten there), `patch_spirv.py to2020` |
| `0x5A27CED7` | as `0x7530EC65`, Longshot v4.0.0 (the scene program its hdr system mod gives PsychoV35's curve) |
| `0xBE01CFA3`, `0xE94C255D` | as `0x526B5218`, Longshot v4.0.0's edge analysis (two of its variants), `patch_spirv.py to2020` |
| `0x065310CC` | as `0x5A27CED7`, on AMD (its driver takes the translation's DenormFlushToZero and DenormPreserve) |
| `0x64877C29` | as `0xC5A85B16`, on AMD |
| `0x3E76BC08` | as `0xE94C255D`, on AMD, `patch_spirv.py to2020` |
| `0xCE4D0E1C` | as `0xB3A6267C`, on AMD (its cooperative matrix network), `patch_spirv.py to709` |
| `0xFEC58AD8` | as `0xFDEDE835`, Longshot v4.3 |
| `0xEE3F4FFA` | as `0xE94C255D`, Longshot v4.3's edge analysis, `patch_spirv.py to2020` |
| `0x6B7DE483` | as `0xB3A6267C`, Longshot v4.3's docked reconstruction network, `patch_spirv.py to709` |

Every known CRC32 key above stays on the fast path. If Longshot translates a program to a new CRC32 hash (a future
Longshot update or another GPU vendor/driver), a universal SPIR-V fallback (`spirv_match_patch.hpp`) inspects the
module's constants, execution model, local size, descriptor bindings, image types and image-operation counts:

- Static replacements (redirected to the existing embedded shaders): PsychoV35 scene mapper without (`0x5A27CED7`) and
  with (`0x126F5FFD`) the 3D local-exposure grid (e.g. `0x13F84367` on Longshot v4.3), HDR10 PQ output encoder
  (`0x0B2E4ECA`), game AA (`0xFEC58AD8`), and Longshot's DLSS RGBA16F output (`0xF844378F`). Logged as
  `replaced 0x… as 0x… (…)`.
- In-memory binary patching (C++20 port of `patch_spirv.py`, baking this session's live settings buffer device address
  into specialization constants 112 and 113): AA edge analysis (`aa_prepare`, converts RGBA `OpImageFetch` BT.709 →
  BT.2020) and the reconstruction network (converts `OpImageWrite` BT.2020 → signed BT.709). Logged as
  `patched 0x… in memory (…)`.
- Anti double-conversion guard: if Longshot's `aa`, `aa_prepare`, `dlss_output`, or `reconstruction` shader already
  contains ITU-R BT.709 ↔ BT.2020 matrix constants (e.g. a future native wide-gamut build), the fallback skips it and
  logs `skipped 0x… (… already BT.709/BT.2020)`.

The RenoDX tab's **Status** section shows each shader role's live status (`exact`, `universal`, `patched`,
`native wide-gamut (skipped)`, or `waiting...`/`idle`), HDR output and settings-buffer health, a mismatch warning if
upscaler/reconstruction is replaced without AA, and a one-shot shader dump control (`renodx-dump-once.flag` →
`renodx-dump-once/`, auto-disarmed on the next launch).

Longshot asks for denormal modes only where the driver supports them, so an AMD GPU gets other SPIR-V (and other
keys) than an NVIDIA one; on AMD the v4.0.0 encoder is `0xC749AC23` again. To dump unreplaced fragment/compute
programs manually, create a `renodx-dump` folder beside the executable (or use the Status section's one-shot button).

The two `.spvasm` sources are made from Longshot's own SPIR-V, dumped as its renderer creates the modules:

```
python patch_spirv.py to2020 compute_526b5218.spv aa_prepare_0x526B5218.comp.spvasm
python patch_spirv.py to709 compute_b3a6267c.spv reconstruction_0xB3A6267C.comp.spvasm
```

## How it differs from zelda-oot-oz

- Programs are swapped when Longshot creates their shader modules (ReShade's `vkCreateShaderModule`, hooked),
  not at pipeline creation: ReShade rebuilds a pipeline whose shader an add-on changes, without Longshot's
  extension state, and the driver faulted on those pipelines.
- Compute pipelines Longshot asks by shader module identifier (from the driver's cache, without code) are answered
  as not cached, so it makes them from their code and every replacement applies (as `RX_VK_MODULE_IDS=0` does).
- Settings are read live through a buffer device address (specialization constants 112 and 113) instead of
  descriptor set 1, which Longshot's pipeline layouts have no room for.
- Not available: Eye Adaptation (needs set 1 state images) and the Reconstruction modes (Longshot's network runs).
- AA Strength defaults to 0, as zelda-oot-oz's author recommends; it never reaches the AA-off path (minimum 1e-6),
  which expects zelda-oot-oz's own direction and reconstruction programs.

## Limitations

- Only the docked 4K reconstruction network and the DLSS output return to BT.709: with FSR, or another network
  size, a custom tonemapper leaves the picture in BT.2020.
- The settings buffer gets its device address through ReShade's allocator, which adds that usage only to buffers
  read by non-pixel shaders. If no address is available, nothing is replaced (logged).

## Verification

1. Build `cmake --build --preset vs-x64-release --target zelda-oot-longshot`; check that
   `build.vs/zelda-oot-longshot.include/embed/` has the eight keys above, each with SpecId 112 and 113.
2. In Longshot with ReShade, HDR tone mapper on PsychoV35: the ReShade log shows `settings at 0x…` and one
   `replaced 0x…` line per program reached (all eight in play with DLSS).
3. RenoDX tab: Tonemapper Vanilla/PsychoV35 and every slider apply immediately; Vanilla has no BT.2020 cast.
4. Longshot's log: `module identifiers (play): ... 0 compute pipelines made by them`, the rest `in no cache`.
5. `cache/longshot_driver_faults.txt` stays absent.
