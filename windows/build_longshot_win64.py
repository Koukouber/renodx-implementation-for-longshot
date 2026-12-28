#!/usr/bin/env python3
"""Cross-compile renodx-zelda-oot-longshot.addon64 for Windows x64 from Linux."""

import argparse
import datetime
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path("/home/antigravity/renodx")
ADDON_NAME = "zelda-oot-longshot"
ADDON_DIR = ROOT / "src" / "games" / ADDON_NAME
BUILD_DIR = ROOT / "build-win64"
INCLUDE_DIR = BUILD_DIR / f"{ADDON_NAME}.include"
EMBED_DIR = INCLUDE_DIR / "embed"
OBJ_DIR = BUILD_DIR / "obj"

SLANGC = Path("/home/antigravity/tools/slang/bin/slangc")
GLSLANG = Path(shutil.which("glslangValidator") or "glslangValidator")
SPIRV_AS = Path(shutil.which("spirv-as") or "spirv-as")
SPIRV_VAL = Path(shutil.which("spirv-val") or "spirv-val")
CLANG_CL = Path(shutil.which("clang-cl-18") or "clang-cl")
LLVM_RC = Path(shutil.which("llvm-rc") or "llvm-rc")
LLD_LINK = Path(shutil.which("lld-link") or "lld-link")
WINSYSROOT = Path("/home/antigravity/tools/xwin-sdk")

HASH_RE = re.compile(r"(0x[0-9A-Fa-f]{8})$")


def run(cmd, **kwargs):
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
        if op == 71 and wc >= 4 and words[at + 2] == 1:
            spec_id_of_result[words[at + 1]] = words[at + 3]
        at += wc

    found_112 = False
    found_113 = False
    at = 5
    while at < len(words) and (words[at] >> 16) != 0:
        wc = words[at] >> 16
        op = words[at] & 0xFFFF
        if op == 50 and wc == 4:
            sid = spec_id_of_result.get(words[at + 2])
            if sid == 112:
                found_112 = True
            elif sid == 113:
                found_113 = True
        at += wc
    return found_112, found_113


def write_embed_header(spv_path: Path, header_path: Path) -> None:
    stem = header_path.stem
    data = spv_path.read_bytes()
    lines = [
        "#pragma once\n",
        f"#ifndef __{stem}_EMBED_FILE\n",
        f"#define __{stem}_EMBED_FILE\n",
        "#include <cstdint>\n",
        "#include <span>\n",
        f"inline constexpr std::uint8_t __{stem}_base[] = {{\n",
    ]
    for i in range(0, len(data), 8):
        chunk = data[i : i + 8]
        lines.append("    " + ", ".join(str(b) for b in chunk) + ",\n")
    lines.extend([
        "};\n",
        f"inline constexpr std::span<const std::uint8_t> __{stem}{{\n",
        f"__{stem}_base\n",
        "};\n",
        "#endif\n",
    ])
    header_path.write_text("".join(lines), encoding="utf-8")


def build_shaders() -> list[str]:
    if EMBED_DIR.exists():
        shutil.rmtree(EMBED_DIR)
    EMBED_DIR.mkdir(parents=True, exist_ok=True)

    stems: list[str] = []
    seen_outputs: set[Path] = set()

    def register_output(path: Path, stem: str):
        if path in seen_outputs:
            raise RuntimeError(f"Duplicate shader output: {path}")
        seen_outputs.add(path)
        stems.append(stem)

    # 1. .slang files
    for src in sorted(ADDON_DIR.glob("*.slang")):
        m = re.match(r"^(.*)\.(frag|vert|comp)\.slang$", src.name)
        if not m:
            continue
        shader_name, target = m.group(1), m.group(2)
        stage = {"frag": "fragment", "vert": "vertex", "comp": "compute"}[target]
        h = extract_hash(shader_name)
        out = EMBED_DIR / f"{h}.spv"
        run([
            SLANGC, src,
            "-stage", stage,
            "-O3", "-g0",
            "-entry", "main",
            "-Wno-30056", "-Wno-15205",
            "-DNDEBUG",
            "-target", "spirv",
            "-o", out,
        ])
        register_output(out, h)

    # 2. .vk.glsl files
    for src in sorted(ADDON_DIR.glob("*.vk.glsl")):
        m = re.match(r"^(.*)\.(frag|vert|comp)\.vk\.glsl$", src.name)
        if not m:
            continue
        shader_name, stage = m.group(1), m.group(2)
        h = extract_hash(shader_name)
        out = EMBED_DIR / f"{h}.spv"
        run([
            GLSLANG,
            "-V", "--target-env", "vulkan1.3",
            "-S", stage,
            "-DNDEBUG",
            "-o", out, src,
        ])
        run([SPIRV_VAL, "--target-env", "vulkan1.3", "--uniform-buffer-standard-layout", out])
        register_output(out, h)

    # 3. .spvasm files
    for src in sorted(ADDON_DIR.glob("*.spvasm")):
        m = re.match(r"^(.*)\.(frag|vert|comp)\.spvasm$", src.name)
        if not m:
            continue
        shader_name = m.group(1)
        h = extract_hash(shader_name)
        out_unval = EMBED_DIR / f"{h}.spv.unvalidated"
        out = EMBED_DIR / f"{h}.spv"
        run([SPIRV_AS, "--preserve-numeric-ids", "--target-env", "vulkan1.3", src, "-o", out_unval])
        val_proc = subprocess.run(
            [str(SPIRV_VAL), "--target-env", "vulkan1.3", "--uniform-buffer-standard-layout", str(out_unval)],
            capture_output=True, text=True,
        )
        if val_proc.returncode != 0:
            print(f"WARN: spirv-val --uniform-buffer-standard-layout failed on {src.name}:\n{val_proc.stderr}")
            raise RuntimeError(f"spirv-val failed on {src.name}")
        out_unval.rename(out)
        register_output(out, h)

    print(f"\nCompiled {len(stems)} shaders. Verifying SPIR-V headers and SpecId 112/113...")
    if len(stems) != 23:
        raise RuntimeError(f"Expected 23 shaders, got {len(stems)}: {stems}")

    for stem in stems:
        spv = EMBED_DIR / f"{stem}.spv"
        has_112, has_113 = check_spec_ids(spv)
        size = spv.stat().st_size
        print(f"  {stem}.spv: {size:7d} bytes | SpecId 112={has_112} 113={has_113}")
        if not (has_112 and has_113):
            raise RuntimeError(f"{spv.name} missing required SpecId 112/113!")
        write_embed_header(spv, EMBED_DIR / f"{stem}.h")

    # Generate embed/shaders.h
    sh_lines = ["#pragma once\n"]
    for stem in stems:
        sh_lines.append(f'#include "./{stem}.h"\n')
    sh_lines.append("#define __CUSTOM_SHADER_ENTRIES \\\n")
    for i, stem in enumerate(stems):
        sep = "\n" if i == len(stems) - 1 else ", \\\n"
        sh_lines.append(f"  CustomShaderEntry({stem}){sep}")
    sh_lines.append("#define __ALL_CUSTOM_SHADERS \\\n  __CUSTOM_SHADER_ENTRIES\n")
    (EMBED_DIR / "shaders.h").write_text("".join(sh_lines), encoding="utf-8")
    print(f"Generated {EMBED_DIR / 'shaders.h'} with {len(stems)} entries.")
    return stems


def generate_resource_rc() -> Path:
    now = datetime.datetime.now(datetime.timezone.utc)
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
    rc_path = INCLUDE_DIR / "resource.rc"
    rc_path.write_text(content, encoding="utf-8")
    print(f"Generated {rc_path} with FileVersion={ver_str}")
    return rc_path


def find_winsysroot_flags() -> tuple[list[str], list[str]]:
    # Check layout produced by xwin --use-winsysroot-style --preserve-ms-arch-notation
    if (WINSYSROOT / "VC").is_dir() and (WINSYSROOT / "Windows Kits").is_dir():
        return [f"/winsysroot{WINSYSROOT}"], [f"/winsysroot:{WINSYSROOT}"]
    raise RuntimeError(f"Unexpected xwin SDK layout in {WINSYSROOT}")


def build_dll():
    OBJ_DIR.mkdir(parents=True, exist_ok=True)
    cl_sysroot, ld_sysroot = find_winsysroot_flags()

    rc_path = generate_resource_rc()
    rc_pre = OBJ_DIR / "resource.pre.rc"
    res_path = OBJ_DIR / "resource.res"
    # Preprocess .rc with clang-cl so winver.h resolves case-insensitively on Linux.
    run([
        CLANG_CL,
        "--target=x86_64-pc-windows-msvc",
        "/nologo",
        "/E",
        "/DRC_INVOKED",
        "/P",
        f"/Fi{rc_pre}",
        *cl_sysroot,
        rc_path,
    ])
    run([LLVM_RC, "/FO", res_path, rc_pre])

    minhook_sources = [
        ROOT / "external/minhook/src/buffer.c",
        ROOT / "external/minhook/src/hook.c",
        ROOT / "external/minhook/src/trampoline.c",
        ROOT / "external/minhook/src/hde/hde64.c",
    ]
    objs: list[Path] = []
    for src in minhook_sources:
        obj = OBJ_DIR / f"{src.stem}.obj"
        run([
            CLANG_CL,
            "--target=x86_64-pc-windows-msvc",
            "/nologo",
            "/c", "/O2", "/MT", "/DNDEBUG",
            "/DWIN32", "/D_WINDOWS",
            *cl_sysroot,
            f"-I{ROOT / 'external/minhook/include'}",
            f"/Fo{obj}",
            src,
        ])
        objs.append(obj)

    addon_obj = OBJ_DIR / "addon.obj"
    run([
        CLANG_CL,
        "--target=x86_64-pc-windows-msvc",
        "/nologo",
        "/c",
        "/std:c++20",
        "/EHsc",
        "/bigobj",
        "/O2", "/Ob2", "/Ot", "/GF",
        "/MT",
        "/DNDEBUG",
        "/DWIN32", "/D_WINDOWS", "/DNOMINMAX", "/D_WINDLL",
        "/D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH",
        *cl_sysroot,
        f"-I{INCLUDE_DIR}",
        f"-I{ROOT / 'external/reshade'}",
        f"-I{ROOT / 'external/minhook/include'}",
        f"-I{ROOT / 'external/json/include'}",
        f"-I{ROOT / 'external/frozen/include'}",
        f"-I{ROOT / 'external/gtl/include'}",
        f"/Fo{addon_obj}",
        ADDON_DIR / "addon.cpp",
    ])
    objs.append(addon_obj)

    out_dll = BUILD_DIR / f"renodx-{ADDON_NAME}.addon64"
    run([
        LLD_LINK,
        "/NOLOGO",
        "/DLL",
        "/MACHINE:X64",
        "/OPT:REF",
        "/OPT:ICF",
        "/INCREMENTAL:NO",
        *ld_sysroot,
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shaders-only", action="store_true")
    ap.add_argument("--dll-only", action="store_true")
    args = ap.parse_args()
    if not args.dll_only:
        build_shaders()
    if not args.shaders_only:
        build_dll()


if __name__ == "__main__":
    main()
