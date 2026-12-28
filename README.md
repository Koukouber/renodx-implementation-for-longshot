# RenoDX Implementation for Longshot

Source code for the Windows and Linux HDR RenoDX implementations targeting **The Legend of Zelda: Ocarina of Time (Switch 2 / Longshot)**, plus a separate experimental Linux `dlssg-open` adaptation for DLSS Frame Generation (2×) on RTX 30-series GPUs.

> **No game data, compiled binaries, or proprietary vendor SDKs/DLLs are included in this repository.**

## Repository Structure

The three components are kept strictly separate:

```text
.
├── shared/                  # Shared C++/header code & base RenoDX shader definitions
│   ├── spirv_match_patch.hpp  # Structural SPIR-V matcher & runtime in-memory patcher
│   └── zelda-oot-oz/          # Base RenoDX HDR shader logic & RENODX_ZELDA_LONGSHOT overrides
├── windows/                 # Windows ReShade add-on (renodx-zelda-oot-longshot.addon64)
│   ├── addon.cpp              # ReShade add-on (Vulkan hooks, BDA settings buffer, UI, 1-click dump)
│   ├── metadata.json
│   ├── patch_spirv.py         # Offline SPIR-V patcher helper
│   ├── build_ci.py            # Portable build script (14 pure-source shaders, no .spvasm needed)
│   ├── build_longshot_win64.py # Legacy Linux → Win64 cross-compile script (clang-cl / lld-link / slangc)
│   ├── shaders/               # Slang / GLSL shader wrappers
│   └── README.md
├── linux/                   # Linux native Vulkan implicit layer (libVkLayer_renodx_zelda_oot_longshot.so)
│   ├── vk_layer.cpp           # Vulkan layer (same 23 shaders, universal matcher, runtime patcher, HDR analysis)
│   ├── vk_layer.map
│   ├── VkLayer_renodx_zelda_oot_longshot.json
│   ├── renodx-longshot-ctl.py # CLI + local Web UI (live tuning, Lilium-style HDR analysis, shader dump)
│   ├── renodx-longshot.ini    # Default configuration
│   ├── install.sh / uninstall.sh
│   ├── build_longshot_linux.py
│   ├── shaders/               # Output shaders including Lilium-style GPU HDR analysis pass
│   └── README.md
└── linux-dlssg-open/        # Separate experimental RTX 3000 DLSS FG (2×) adaptation for Linux
    ├── nvml_shim.c            # Minimal libnvidia-ml.so.1 shim (nvmlDeviceGetArchitecture only)
    ├── cubin_layer.cpp        # VK_LAYER_DLSSG_OPEN_cubin (sm_86 retargeting on vkCreateCuModuleNVX)
    ├── cubin_layer.map
    ├── VkLayer_dlssg_open.json
    ├── dlssg-open-longshot    # Launcher wrapper (sets LD_LIBRARY_PATH + DLSSG_OPEN_ENABLE=1)
    ├── dlssg-open-check       # Diagnostic script
    ├── install.sh / uninstall.sh
    ├── UPSTREAM_COMMIT.txt
    ├── LICENSE                # MIT license (from dniminenn/dlssg-open)
    └── README.md
```

## Key Technical Highlights (for Longshot Developers)

1. **Zero game source modifications required**:
   - **Windows**: ReShade `.addon64` hooking Vulkan pipeline/shader creation (`VK_KHR_buffer_device_address` settings buffer + `spirv_match_patch.hpp`).
   - **Linux**: Standalone implicit Vulkan layer activated only when `LONGSHOT_RENODX=1` is set (e.g., via `longshot_env.txt`).
2. **Resilient across Longshot updates (`shared/spirv_match_patch.hpp`)**:
   - Exact CRC32 hash lookup for known shaders first.
   - Structural SPIR-V fallback matcher when hashes shift between Longshot versions.
   - Runtime in-memory SPIR-V patching for `AA Prepare` and `Reconstruction` passes (no hardcoded raw binary dumps required).
3. **Real-time HDR Analysis on Linux (`linux/shaders/output_with_analysis.frag.slang`)**:
   - Single-pass GPU analysis computing Peak RGB (MaxCLL), Peak Luminance (Y), FALL, Min Black, Gamut CSP coverage (BT.709 / DCI-P3 / BT.2020), and a 16-bin Nits histogram, with optional Heatmap Nits and Gamut CSP overlays.
   - Verified live on RTX 3090 with `HDR10 (PQ BT.2020)` and all 7 shader passes green.
4. **Separate `linux-dlssg-open/`**:
   - Built from MIT-licensed `dniminenn/dlssg-open` (`native/`, see `linux-dlssg-open/UPSTREAM_COMMIT.txt`).
   - Fixed `GLIBC_2.38`/`GLIBC_2.35` symbol dependencies for broad distro compatibility (`GLIBC <= 2.34`).
   - Tested on RTX 3090 with Longshot Linux: NVML architecture spoof (`7 → 8` for `libnvidia-ngx.so` only) and `VK_LAYER_DLSSG_OPEN_cubin` load cleanly alongside RenoDX.

## Automated Builds & Releases (GitHub Actions)

Three separate workflows compile everything cleanly from source (**zero game-derived `.spvasm` dumps, zero proprietary NVIDIA files**) and publish ready-to-use binaries to GitHub Releases:

| Component | Workflow | Tag trigger | Output |
|---|---|---|---|
| **Windows RenoDX** | `.github/workflows/release-windows.yml` | `windows-*` or `v*` | `renodx-zelda-oot-longshot.addon64` + `renodx-zelda-oot-longshot-windows.zip` |
| **Linux RenoDX** | `.github/workflows/release-linux-renodx.yml` | `linux-renodx-*` | `renodx-zelda-oot-longshot-linux.zip` |
| **Linux `dlssg-open`** | `.github/workflows/release-linux-dlssg-open.yml` | `linux-dlssg-open-*` | `dlssg-open-longshot-linux.zip` |

Each workflow can also be triggered manually from **Actions → Run workflow**.

## Notes on Omitted Files

- Raw disassembled game SPIR-V files (`*.spvasm`) are intentionally omitted to avoid redistributing shader binaries derived from the game. Runtime patching is handled by `shared/spirv_match_patch.hpp`, and `windows/patch_spirv.py` documents the offline transformations.
- Compiled `.addon64` / `.so` binaries and upstream RenoDX dependencies are not committed here.

## Credits

- **RenoDX** & base `zelda-oot-oz` shaders by **Shortfuse** and contributors.
- **dlssg-open** by **dniminenn** (MIT license, see `linux-dlssg-open/LICENSE`).
- **Longshot** by **MagicBeanDev** and contributors.
