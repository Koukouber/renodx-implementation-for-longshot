#!/usr/bin/env python3
"""Build and verify libVkLayer_renodx_zelda_oot_longshot.so for Linux x86-64."""

import argparse
import datetime
import re
import shutil
import struct
import subprocess
from pathlib import Path

ROOT = Path("/home/antigravity/renodx")
ADDON_NAME = "zelda-oot-longshot"
ADDON_DIR = ROOT / "src" / "games" / ADDON_NAME
LINUX_DIR = ADDON_DIR / "linux"
BUILD_DIR = ROOT / "build-linux"
INCLUDE_DIR = BUILD_DIR / f"{ADDON_NAME}.include"
EMBED_DIR = INCLUDE_DIR / "embed"
SO_OUT = BUILD_DIR / "libVkLayer_renodx_zelda_oot_longshot.so"

SLANGC = Path("/home/antigravity/tools/slang/bin/slangc")
GLSLANG = Path(shutil.which("glslangValidator") or "glslangValidator")
SPIRV_AS = Path(shutil.which("spirv-as") or "spirv-as")
SPIRV_VAL = Path(shutil.which("spirv-val") or "spirv-val")
GXX = Path(shutil.which("g++") or "g++")

HASH_RE = re.compile(r"(0x[0-9A-Fa-f]{8})$")
EXPECTED_EXPORTS = {
    "renodx_NegotiateLoaderLayerInterfaceVersion",
    "renodx_GetInstanceProcAddr",
    "renodx_GetDeviceProcAddr",
}
ALLOWED_NEEDED = {"libc.so.6", "libstdc++.so.6", "libm.so.6"}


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

    for src in sorted(ADDON_DIR.glob("*.slang")):
        m = re.match(r"^(.*)\.(frag|vert|comp)\.slang$", src.name)
        if not m:
            continue
        shader_name, target = m.group(1), m.group(2)
        stage = {"frag": "fragment", "vert": "vertex", "comp": "compute"}[target]
        h = extract_hash(shader_name)
        out = EMBED_DIR / f"{h}.spv"
        override = LINUX_DIR / src.name
        compile_src = override if override.is_file() else src
        if override.is_file():
            print(f"  [linux override] {src.name} -> {override}")
        run([
            SLANGC, compile_src,
            "-stage", stage,
            "-O3", "-g0",
            "-entry", "main",
            "-Wno-30056", "-Wno-15205",
            "-DNDEBUG",
            "-target", "spirv",
            "-o", out,
        ])
        if override.is_file():
            run([SPIRV_VAL, "--target-env", "vulkan1.3", "--uniform-buffer-standard-layout", out])
        register_output(out, h)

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
            raise RuntimeError(f"spirv-val failed on {src.name}:\n{val_proc.stderr}")
        out_unval.rename(out)
        register_output(out, h)

    print(f"\nCompiled {len(stems)} shaders. Verifying SPIR-V headers and SpecId 112/113...")
    if len(stems) != 23:
        raise RuntimeError(f"Expected 23 shaders, got {len(stems)}: {stems}")

    for stem in stems:
        spv = EMBED_DIR / f"{stem}.spv"
        has_112, has_113 = check_spec_ids(spv)
        print(f"  {stem}.spv: {spv.stat().st_size:7d} bytes | SpecId 112={has_112} 113={has_113}")
        if not (has_112 and has_113):
            raise RuntimeError(f"{spv.name} missing required SpecId 112/113!")
        write_embed_header(spv, EMBED_DIR / f"{stem}.h")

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


def generate_version_header() -> str:
    now = datetime.datetime.now(datetime.timezone.utc)
    ver_str = now.strftime("0.%Y.%m%d.%H%M")
    INCLUDE_DIR.mkdir(parents=True, exist_ok=True)
    header = INCLUDE_DIR / "layer_version.h"
    header.write_text(f'#pragma once\n#define RENODX_LINUX_LAYER_VERSION_STR "{ver_str}"\n', encoding="utf-8")
    print(f"Generated {header} with version={ver_str}")
    return ver_str


def build_so() -> None:
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    run([
        GXX,
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-fPIC",
        "-shared",
        "-fvisibility=hidden",
        "-fvisibility-inlines-hidden",
        "-ffunction-sections",
        "-fdata-sections",
        "-fno-exceptions",
        "-fno-rtti",
        "-Wl,--gc-sections",
        "-Wl,-z,defs",
        "-Wl,-Bsymbolic",
        f"-Wl,--version-script={LINUX_DIR / 'vk_layer.map'}",
        f"-I{INCLUDE_DIR}",
        LINUX_DIR / "vk_layer.cpp",
        "-o",
        SO_OUT,
        "-lm",
    ])
    run(["strip", "--strip-unneeded", SO_OUT])
    print(f"\nBuilt {SO_OUT} ({SO_OUT.stat().st_size} bytes)")


def parse_ver_tuple(prefix: str, name: str) -> tuple[int, ...] | None:
    if not name.startswith(prefix):
        return None
    parts = name[len(prefix) :].split(".")
    try:
        return tuple(int(p) for p in parts)
    except ValueError:
        return None


def verify_so(ver_str: str) -> None:
    print("\n=== Verifying Linux Vulkan Layer binary ===")
    file_out = subprocess.check_output(["file", str(SO_OUT)], text=True).strip()
    print("file:", file_out)
    assert "ELF 64-bit LSB shared object, x86-64" in file_out, f"Unexpected binary type: {file_out}"

    nm_out = subprocess.check_output(["nm", "-D", "--defined-only", str(SO_OUT)], text=True)
    exports = set()
    for line in nm_out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] in ("T", "D", "R", "B", "W"):
            exports.add(parts[2])
    print("exports:", sorted(exports))
    assert exports == EXPECTED_EXPORTS, f"Unexpected exported symbols: {exports} (expected {EXPECTED_EXPORTS})"

    dyn_out = subprocess.check_output(["readelf", "-d", str(SO_OUT)], text=True)
    needed = set(re.findall(r"Shared library: \[([^\]]+)\]", dyn_out))
    print("NEEDED:", sorted(needed))
    assert "libvulkan.so.1" not in needed, "Must NOT link against libvulkan.so.1!"
    extra = needed - ALLOWED_NEEDED
    assert not extra, f"Unexpected NEEDED libraries: {sorted(extra)}"

    ver_out = subprocess.check_output(["readelf", "-V", str(SO_OUT)], text=True)
    glibc_vers = sorted(set(re.findall(r"Name: (GLIBC_[0-9.]+)", ver_out)),
                        key=lambda s: parse_ver_tuple("GLIBC_", s) or ())
    glibcxx_vers = sorted(set(re.findall(r"Name: (GLIBCXX_[0-9.]+)", ver_out)),
                          key=lambda s: parse_ver_tuple("GLIBCXX_", s) or ())
    print("GLIBC versions:", glibc_vers)
    print("GLIBCXX versions:", glibcxx_vers)
    for g in glibc_vers:
        vt = parse_ver_tuple("GLIBC_", g)
        assert vt is not None and vt <= (2, 34), f"GLIBC symbol too new: {g}"
    for gx in glibcxx_vers:
        vt = parse_ver_tuple("GLIBCXX_", gx)
        assert vt is not None and vt <= (3, 4, 29), f"GLIBCXX symbol too new: {gx}"

    so_bytes = SO_OUT.read_bytes()
    spvs = sorted(EMBED_DIR.glob("*.spv"))
    assert len(spvs) == 23, f"Expected 23 SPVs, got {len(spvs)}"
    missing = [p.name for p in spvs if p.read_bytes() not in so_bytes]
    assert not missing, f"Missing embedded SPVs in .so: {missing}"
    assert ver_str.encode("utf-8") in so_bytes, f"Version string {ver_str} not found in .so"
    for out_hash in ("0x0B2E4ECA", "0xC749AC23"):
        dis = subprocess.check_output(["spirv-dis", str(EMBED_DIR / f"{out_hash}.spv")], text=True)
        assert "SharedGpuBuffer" in dis, f"{out_hash}.spv missing SharedGpuBuffer"
        assert "MemberDecorate %SharedGpuBuffer_natural 2 Offset 72" in dis, (
            f"{out_hash}.spv analysis_flags offset mismatch:\n"
            + "\n".join(l for l in dis.splitlines() if "SharedGpuBuffer" in l and "Offset" in l)
        )
        assert "MemberDecorate %SharedGpuBuffer_natural 3 Offset 76" in dis, f"{out_hash}.spv write_slot offset != 76"
        assert "MemberDecorate %SharedGpuBuffer_natural 4 Offset 80" in dis, f"{out_hash}.spv heatmap_max_nits offset != 80"
        assert "MemberDecorate %SharedGpuBuffer_natural 6 Offset 128" in dis, f"{out_hash}.spv slots offset != 128"
        assert "ArrayStride 384" in dis, f"{out_hash}.spv slots[3] ArrayStride != 384"
        assert "ArrayStride 128" in dis, f"{out_hash}.spv AnalysisSlot ArrayStride != 128"
    print(f"OK: 23/23 embedded SPVs found verbatim; SharedGpuBuffer offsets verified; version={ver_str} found.")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shaders-only", action="store_true")
    ap.add_argument("--so-only", action="store_true")
    args = ap.parse_args()
    if not args.so_only:
        build_shaders()
    ver_str = generate_version_header()
    if not args.shaders_only:
        build_so()
        verify_so(ver_str)


if __name__ == "__main__":
    main()
