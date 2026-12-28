#!/usr/bin/env python3
"""Portable build script for renodx-zelda-oot-longshot.addon64 (zero game-derived .spvasm required).

Compiles the 14 pure-source shaders (.slang + .vk.glsl), verifies SPIR-V headers and
SpecId 112/113, embeds them into shaders.h, and builds the Windows x64 ReShade add-on.
At runtime, shared/spirv_match_patch.hpp dynamically matches and patches AA Prepare
and Reconstruction shaders in memory across Longshot updates.

Supports:
  - Native MSVC on Windows (cl.exe / rc.exe / link.exe)
  - Linux -> Windows x64 cross-compile (clang-cl / llvm-rc / lld-link + xwin SDK)
"""

from __future__ import annotations

import argparse
import datetime
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ADDON_NAME = "zelda-oot-longshot"
EXPECTED_SOURCE_SHADERS = 14
HASH_RE = re.compile(r"(0x[0-9A-Fa-f]{8})$")


def run(cmd: list[str | Path], **kwargs) -> None:
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kwargs)


def extract_hash(stem: str) -> str:
    m = HASH_RE.search(stem)
    if not m:
        raise RuntimeError(f"Could not extract 8-hex CRC32 hash from '{stem}'")
    return m.group(1)


def check_spec_ids(spv_path: Path) -> tuple[bool, bool]:
    data = spv_path.read_bytes()
    if len(data) % 4 != 0 or len(data) < 20:
        raise RuntimeError(f"{spv_path}: invalid SPIR-V byte length {len(data)}")
    words = struct.unpack(f"<{len(data) // 4}I", data)
    if words[0] != 0x07230203:
        raise RuntimeError(f"{spv_path}: bad SPIR-V magic 0x{words[0]:08X}")

    spec_id_of_result: dict[int, int] = {}
    at = 5
    while at < len(words) and (words[at] >> 16) != 0:
        wc = words[at] >> 16
        op = words[at] & 0xFFFF
        if at + wc > len(words):
            raise RuntimeError(f"{spv_path}: truncated instruction at word {at}")
        if op == 71 and wc >= 4 and words[at + 2] == 1:  # OpDecorate SpecId
            spec_id_of_result[words[at + 1]] = words[at + 3]
        at += wc

    has_112 = False
    has_113 = False
    at = 5
    while at < len(words) and (words[at] >> 16) != 0:
        wc = words[at] >> 16
        op = words[at] & 0xFFFF
        if op == 50 and wc == 4:  # OpSpecConstant 32-bit
            sid = spec_id_of_result.get(words[at + 2])
            if sid == 112:
                has_112 = True
            elif sid == 113:
                has_113 = True
        at += wc
    return has_112, has_113


def write_embed_header(spv_path: Path, out_h: Path) -> None:
    raw = spv_path.read_bytes()
    if len(raw) % 4 != 0:
        raise RuntimeError(f"{spv_path}: byte length {len(raw)} not multiple of 4")
    stem = spv_path.stem
    lines = [
        "#pragma once\n",
        "#include <cstdint>\n",
        "#include <span>\n",
        f"alignas(4) static constexpr uint8_t _{stem}[] = {{\n",
    ]
    for i in range(0, len(raw), 16):
        chunk = raw[i : i + 16]
        lines.append("  " + ", ".join(f"0x{b:02X}" for b in chunk) + ",\n")
    lines.append("};\n")
    lines.append(
        f"static constexpr std::span<const uint8_t> __{stem} = {{_{stem}, sizeof(_{stem})}};\n"
    )
    out_h.write_text("".join(lines), encoding="utf-8")


def find_tool(explicit: str | None, *candidates: str) -> Path:
    if explicit:
        p = Path(explicit)
        if not p.exists():
            raise RuntimeError(f"Tool not found: {p}")
        return p
    for name in candidates:
        found = shutil.which(name)
        if found:
            return Path(found)
    raise RuntimeError(f"Could not find any of: {', '.join(candidates)}")


def build_shaders(
    addon_dir: Path,
    embed_dir: Path,
    slangc: Path,
    glslang: Path,
    spirv_val: Path | None,
) -> list[str]:
    if embed_dir.exists():
        shutil.rmtree(embed_dir)
    embed_dir.mkdir(parents=True, exist_ok=True)

    stems: list[str] = []
    seen_outputs: set[Path] = set()

    def register_output(path: Path, stem: str) -> None:
        if path in seen_outputs:
            raise RuntimeError(f"Duplicate shader output: {path}")
        seen_outputs.add(path)
        stems.append(stem)

    # 1. .slang files
    for src in sorted(addon_dir.glob("*.slang")):
        m = re.match(r"^(.*)\.(frag|vert|comp)\.slang$", src.name)
        if not m:
            continue
        shader_name, target = m.group(1), m.group(2)
        stage = {"frag": "fragment", "vert": "vertex", "comp": "compute"}[target]
        h = extract_hash(shader_name)
        out = embed_dir / f"{h}.spv"
        run([
            slangc,
            src,
            "-stage",
            stage,
            "-O3",
            "-g0",
            "-entry",
            "main",
            "-Wno-30056",
            "-Wno-15205",
            "-DNDEBUG",
            "-target",
            "spirv",
            "-o",
            out,
        ])
        register_output(out, h)

    # 2. .vk.glsl files
    for src in sorted(addon_dir.glob("*.vk.glsl")):
        m = re.match(r"^(.*)\.(frag|vert|comp)\.vk\.glsl$", src.name)
        if not m:
            continue
        shader_name, stage = m.group(1), m.group(2)
        h = extract_hash(shader_name)
        out = embed_dir / f"{h}.spv"
        run([
            glslang,
            "-V",
            "--target-env",
            "vulkan1.3",
            "-S",
            stage,
            "-DNDEBUG",
            "-o",
            out,
            src,
        ])
        if spirv_val is not None:
            run([
                spirv_val,
                "--target-env",
                "vulkan1.3",
                "--uniform-buffer-standard-layout",
                out,
            ])
        register_output(out, h)

    print(f"\nCompiled {len(stems)} pure-source shaders. Verifying SPIR-V headers and SpecId 112/113...")
    if len(stems) != EXPECTED_SOURCE_SHADERS:
        raise RuntimeError(f"Expected {EXPECTED_SOURCE_SHADERS} shaders, got {len(stems)}: {stems}")

    for stem in stems:
        spv = embed_dir / f"{stem}.spv"
        has_112, has_113 = check_spec_ids(spv)
        print(f"  {stem}.spv: {spv.stat().st_size:7d} bytes | SpecId 112={has_112} 113={has_113}")
        if not (has_112 and has_113):
            raise RuntimeError(f"{spv.name} missing required SpecId 112/113!")
        write_embed_header(spv, embed_dir / f"{stem}.h")

    sh_lines = ["#pragma once\n"]
    for stem in stems:
        sh_lines.append(f'#include "./{stem}.h"\n')
    sh_lines.append("#define __CUSTOM_SHADER_ENTRIES \\\n")
    for i, stem in enumerate(stems):
        sep = "\n" if i == len(stems) - 1 else ", \\\n"
        sh_lines.append(f"  CustomShaderEntry({stem}){sep}")
    sh_lines.append("#define __ALL_CUSTOM_SHADERS \\\n  __CUSTOM_SHADER_ENTRIES\n")
    (embed_dir / "shaders.h").write_text("".join(sh_lines), encoding="utf-8")
    print(f"Generated {embed_dir / 'shaders.h'} with {len(stems)} entries.")
    return stems


def generate_resource_rc(include_dir: Path, version_override: str | None) -> tuple[Path, str]:
    now = datetime.datetime.now(datetime.timezone.utc)
    if version_override:
        parts = [int(x) for x in version_override.split(".")]
        if len(parts) != 4:
            raise RuntimeError(f"Version override must be A.B.C.D, got: {version_override}")
        ver_rc = ",".join(str(p) for p in parts)
        ver_str = version_override
    else:
        ver_parts = [0, now.year, int(now.strftime("%m%d")), int(now.strftime("%H%M"))]
        ver_rc = ",".join(str(p) for p in ver_parts)
        ver_str = now.strftime("0.%Y.%m%d.%H%M")

    content = f"""
#include <winver.h>

#ifndef VER_FILEVERSION
#define VER_FILEVERSION {ver_rc}
#endif

#ifndef VER_FILEVERSION_STR
#define VER_FILEVERSION_STR "{ver_str}\\0"
#endif

#ifndef DEBUG
#define VER_DEBUG 0
#else
#define VER_DEBUG VS_FF_DEBUG
#endif

1 VERSIONINFO
FILEVERSION VER_FILEVERSION
FILETYPE VFT_DLL
FILEFLAGS VER_DEBUG
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "OriginalFilename", "renodx-{ADDON_NAME}.addon64\\0"
      VALUE "FileVersion", VER_FILEVERSION_STR
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"""
    rc_path = include_dir / "resource.rc"
    rc_path.write_text(content, encoding="utf-8")
    print(f"Generated {rc_path} with FileVersion={ver_str}")
    return rc_path, ver_str


def build_dll(
    renodx_root: Path,
    addon_dir: Path,
    build_dir: Path,
    include_dir: Path,
    cross_win64: bool,
    winsysroot: Path | None,
    version_override: str | None,
) -> Path:
    obj_dir = build_dir / "obj"
    obj_dir.mkdir(parents=True, exist_ok=True)
    rc_path, _ver_str = generate_resource_rc(include_dir, version_override)

    if cross_win64:
        if not winsysroot or not (winsysroot / "VC").is_dir() or not (winsysroot / "Windows Kits").is_dir():
            raise RuntimeError(f"Invalid --winsysroot for cross-compile: {winsysroot}")
        cc = find_tool(None, "clang-cl-18", "clang-cl")
        rc = find_tool(None, "llvm-rc")
        linker = find_tool(None, "lld-link")
        cl_extra = ["--target=x86_64-pc-windows-msvc", f"/winsysroot{winsysroot}"]
        cl_cxx_extra = ["/D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH"]
        ld_extra = [f"/winsysroot:{winsysroot}"]

        rc_pre = obj_dir / "resource.pre.rc"
        res_path = obj_dir / "resource.res"
        run([cc, *cl_extra, "/nologo", "/E", "/DRC_INVOKED", "/P", f"/Fi{rc_pre}", rc_path])
        run([rc, "/FO", res_path, rc_pre])
    else:
        cc = find_tool(None, "cl.exe", "cl")
        rc = find_tool(None, "rc.exe", "rc")
        linker = find_tool(None, "link.exe", "link")
        cl_extra = []
        cl_cxx_extra = []
        ld_extra = []

        res_path = obj_dir / "resource.res"
        run([rc, "/nologo", f"/fo{res_path}", rc_path])

    minhook_sources = [
        renodx_root / "external/minhook/src/buffer.c",
        renodx_root / "external/minhook/src/hook.c",
        renodx_root / "external/minhook/src/trampoline.c",
        renodx_root / "external/minhook/src/hde/hde64.c",
    ]
    objs: list[Path] = []
    for src in minhook_sources:
        obj = obj_dir / f"{src.stem}.obj"
        run([
            cc,
            *cl_extra,
            "/nologo",
            "/c",
            "/O2",
            "/MT",
            "/DNDEBUG",
            "/DWIN32",
            "/D_WINDOWS",
            f"-I{renodx_root / 'external/minhook/include'}",
            f"/Fo{obj}",
            src,
        ])
        objs.append(obj)

    addon_obj = obj_dir / "addon.obj"
    run([
        cc,
        *cl_extra,
        "/nologo",
        "/c",
        "/std:c++20",
        "/EHsc",
        "/bigobj",
        "/O2",
        "/Ob2",
        "/Ot",
        "/GF",
        "/MT",
        "/DNDEBUG",
        "/DWIN32",
        "/D_WINDOWS",
        "/DNOMINMAX",
        "/D_WINDLL",
        *cl_cxx_extra,
        f"-I{include_dir}",
        f"-I{renodx_root / 'external/reshade'}",
        f"-I{renodx_root / 'external/minhook/include'}",
        f"-I{renodx_root / 'external/json/include'}",
        f"-I{renodx_root / 'external/frozen/include'}",
        f"-I{renodx_root / 'external/gtl/include'}",
        f"/Fo{addon_obj}",
        addon_dir / "addon.cpp",
    ])
    objs.append(addon_obj)

    out_dll = build_dir / f"renodx-{ADDON_NAME}.addon64"
    run([
        linker,
        "/NOLOGO",
        "/DLL",
        "/MACHINE:X64",
        "/OPT:REF",
        "/OPT:ICF",
        "/INCREMENTAL:NO",
        *ld_extra,
        f"/OUT:{out_dll}",
        *objs,
        res_path,
        "kernel32.lib",
        "user32.lib",
        "gdi32.lib",
        "advapi32.lib",
        "shell32.lib",
        "ole32.lib",
        "oleaut32.lib",
        "uuid.lib",
        "comdlg32.lib",
        "version.lib",
        "dxgi.lib",
    ])
    print(f"\nBuilt {out_dll} ({out_dll.stat().st_size} bytes)")
    return out_dll


def main() -> None:
    ap = argparse.ArgumentParser(description="Build renodx-zelda-oot-longshot.addon64 without .spvasm dumps")
    ap.add_argument("--renodx-root", type=Path, required=True, help="Path to clshortfuse/renodx checkout")
    ap.add_argument("--build-dir", type=Path, default=None, help="Output build directory")
    ap.add_argument("--slangc", type=str, default=None, help="Path to slangc")
    ap.add_argument("--glslang", type=str, default=None, help="Path to glslangValidator")
    ap.add_argument("--spirv-val", type=str, default=None, help="Optional path to spirv-val")
    ap.add_argument("--cross-win64", action="store_true", help="Cross-compile from Linux via clang-cl/lld-link")
    ap.add_argument("--winsysroot", type=Path, default=None, help="xwin SDK root for --cross-win64")
    ap.add_argument("--version", type=str, default=None, help="Optional FileVersion A.B.C.D")
    args = ap.parse_args()

    renodx_root = args.renodx_root.resolve()
    addon_dir = renodx_root / "src" / "games" / ADDON_NAME
    if not addon_dir.is_dir():
        raise RuntimeError(f"Expected addon directory not found: {addon_dir}")

    build_dir = (args.build_dir or (renodx_root / "build-win64-ci")).resolve()
    include_dir = build_dir / f"{ADDON_NAME}.include"
    embed_dir = include_dir / "embed"

    slangc = find_tool(args.slangc, "slangc.exe", "slangc")
    glslang = find_tool(args.glslang, "glslangValidator.exe", "glslangValidator", "glslang")
    spirv_val: Path | None = None
    if args.spirv_val:
        spirv_val = find_tool(args.spirv_val)
    else:
        found_val = shutil.which("spirv-val.exe") or shutil.which("spirv-val")
        if found_val:
            spirv_val = Path(found_val)

    build_shaders(addon_dir, embed_dir, slangc, glslang, spirv_val)
    build_dll(
        renodx_root,
        addon_dir,
        build_dir,
        include_dir,
        cross_win64=args.cross_win64 or (sys.platform != "win32"),
        winsysroot=args.winsysroot.resolve() if args.winsysroot else None,
        version_override=args.version,
    )


if __name__ == "__main__":
    main()
