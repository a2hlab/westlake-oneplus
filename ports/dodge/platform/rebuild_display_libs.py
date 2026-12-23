#!/usr/bin/env python3
"""Rebuild patched Qualcomm DRM display composer & buffer allocator libraries for OnePlus 13 (dodge).

Extracts the exact compile and link commands for:
  - libdisplay_composer_vendor.z.so
  - libdisplay_buffer_vendor.z.so
directly from a completed OpenHarmony 7.0 out/fajita ninja build tree, applies the
Qualcomm MSM DRM/SDE display patches (0001, 0003, 0004, 0005, 0007, 0008 from
westlake-oneplus/ports/larry/platform/) to a temporary copy of
device/soc/qualcomm/sdm845/hardware/display/src/, and compiles both libraries without
touching the OpenHarmony source tree.

Usage (on the Linux build server, from ports/dodge/):
  python3 platform/rebuild_display_libs.py \
      --oh-root ~/oh70/src \
      --patches-dir ../larry/platform \
      --extra-patch platform/0009-dodge-dsi-primary-connector.patch \
      --extra-patch platform/0010-dodge-gbm-mmap-dumb-fallback.patch \
      --out ./out/display-libs
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import tempfile
from pathlib import Path

PATCH_PREFIXES = ("0001-", "0003-", "0004-", "0005-", "0007-", "0008-")

TARGETS = {
    "composer": {
        "subdir": "display_device",
        "lib_name": "libdisplay_composer_vendor.z.so",
        "ninja_rel": "obj/device/soc/qualcomm/sdm845/hardware/display/display_composer_vendor.ninja",
    },
    "buffer": {
        "subdir": "display_gralloc",
        "lib_name": "libdisplay_buffer_vendor.z.so",
        "ninja_rel": "obj/device/soc/qualcomm/sdm845/hardware/display/libdisplay_buffer_vendor.ninja",
    },
}


def find_ninja_bin(oh_root: Path) -> Path:
    for cand in (
        oh_root / "prebuilts/build-tools/linux-x86/bin/ninja",
        Path("/usr/bin/ninja"),
    ):
        if cand.is_file():
            return cand
    found = shutil.which("ninja")
    if not found:
        raise RuntimeError("ninja binary not found")
    return Path(found)


def find_target_ninja(out_dir: Path, lib_name: str, hint_rel: str) -> Path:
    hint = out_dir / hint_rel
    if hint.is_file():
        return hint
    display_obj = out_dir / "obj/device/soc/qualcomm/sdm845/hardware/display"
    for nf in sorted(display_obj.rglob("*.ninja")):
        if lib_name in nf.read_text(errors="ignore"):
            return nf
    raise FileNotFoundError(f"could not locate ninja file building {lib_name}")


def extract_link_rule(ninja_text: str, lib_name: str) -> tuple[str, list[str]]:
    """Return (primary_output, explicit_solink_inputs_plus_libs) from a GN-generated .ninja file."""
    m = re.search(rf"^build\s+([^\s:]*{re.escape(lib_name)})[^:]*:\s*solink\s+([^\n]+)", ninja_text, re.M)
    if not m:
        raise RuntimeError(f"no solink build rule for {lib_name} found in ninja file")
    target = m.group(1)
    # Explicit inputs precede the first '|' (implicit deps) or '||' (order-only deps).
    rhs = m.group(2).split(" | ", 1)[0].split(" || ", 1)[0]
    inputs = shlex.split(rhs)
    # Append the rule's `libs = ...` line (included inside GN's $rspfile_content alongside $in $solibs).
    tail = ninja_text[m.end() :]
    for line in tail.splitlines():
        if line and not line.startswith(" "):
            break
        stripped = line.strip()
        if stripped.startswith("libs ="):
            inputs.extend(shlex.split(stripped.split("=", 1)[1]))
            break
    return target, inputs


def extract_link_target(ninja_text: str, lib_name: str) -> str:
    return extract_link_rule(ninja_text, lib_name)[0]


def extract_commands(ninja_bin: Path, out_dir: Path, target_output: str) -> tuple[list[dict], list[str]]:
    """Use `ninja -t commands` to recover exact compile and link lines for target_output."""
    raw = subprocess.check_output(
        [str(ninja_bin), "-C", str(out_dir), "-w", "dupbuild=warn", "-t", "commands", target_output],
        text=True,
    )
    compiles = []
    link_cmd = None
    for line in raw.splitlines():
        line = line.strip()
        if not line:
            continue
        if "clang++" in line and " -c " in line and "sdm845/hardware/display/src/" in line:
            compiles.append(line)
        if f"/{Path(target_output).name}" in line or f" {target_output}" in line:
            if "solink" in line or "clang++" in line or "ld.lld" in line or "-- " in line:
                link_cmd = line
    if not compiles or not link_cmd:
        raise RuntimeError(
            f"failed to extract commands for {target_output} (compiles={len(compiles)}, link={bool(link_cmd)})"
        )
    return compiles, link_cmd


def apply_display_patches(
    oh_root: Path, patches_dir: Path, scratch_tree: Path, extra_patches: list[Path] | None = None
) -> Path:
    rel_display = Path("device/soc/qualcomm/sdm845/hardware/display")
    src_orig = oh_root / rel_display / "src"
    dst_display = scratch_tree / rel_display
    dst_display.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src_orig, dst_display / "src")
    # Normalize CRLF -> LF in the temporary copy so both CRLF and LF patches apply cleanly.
    for src_file in (dst_display / "src").rglob("*"):
        if src_file.is_file():
            raw = src_file.read_bytes()
            if b"\r\n" in raw:
                src_file.write_bytes(raw.replace(b"\r\n", b"\n"))

    patch_files: list[Path] = []
    for prefix in PATCH_PREFIXES:
        matches = sorted(patches_dir.glob(f"{prefix}*.patch"))
        if len(matches) != 1:
            raise FileNotFoundError(f"expected 1 patch matching {prefix}*.patch in {patches_dir}, got {matches}")
        patch_files.append(matches[0])
    if extra_patches:
        patch_files.extend(extra_patches)

    for patch_file in patch_files:
        patch_bytes = patch_file.read_bytes().replace(b"\r\n", b"\n")
        p = subprocess.run(
            ["patch", "-p1", "-N", "-l"],
            cwd=scratch_tree,
            input=patch_bytes,
            capture_output=True,
        )
        if p.returncode != 0:
            raise RuntimeError(
                f"patch failed: {patch_file.name}\n"
                f"{p.stdout.decode(errors='replace')}\n{p.stderr.decode(errors='replace')}"
            )
    return dst_display / "src"


def rebuild_one(
    *,
    name: str,
    spec: dict,
    oh_root: Path,
    out_dir: Path,
    ninja_bin: Path,
    patched_src_root: Path,
    work_root: Path,
    out_dir_libs: Path,
) -> Path:
    lib_name = spec["lib_name"]
    nf = find_target_ninja(out_dir, lib_name, spec["ninja_rel"])
    target_output, solink_inputs = extract_link_rule(nf.read_text(), lib_name)
    compile_lines, link_line = extract_commands(ninja_bin, out_dir, target_output)

    work = work_root / name
    work.mkdir(parents=True, exist_ok=True)
    patched_subdir = patched_src_root / spec["subdir"]

    def compile_one(cmd_line: str) -> tuple[str, str]:
        tokens = shlex.split(cmd_line)
        cc_idx = next(i for i, a in enumerate(tokens) if a.endswith("/clang++") or a == "clang++")
        cc = tokens[cc_idx:]
        src_arg = cc[cc.index("-c") + 1]
        src_name = Path(src_arg).name
        if not (patched_subdir / src_name).is_file():
            # Keep non-matching helper source untouched
            return "", ""
        old_obj = cc[cc.index("-o") + 1]
        new_obj = str(work / (Path(src_name).stem + ".o"))
        cc.insert(1, f"-I{patched_subdir}")
        cc[cc.index("-c") + 1] = str(patched_subdir / src_name)
        cc[cc.index("-o") + 1] = new_obj
        if "-MF" in cc:
            cc[cc.index("-MF") + 1] = str(work / (Path(src_name).stem + ".d"))
        p = subprocess.run(cc, cwd=out_dir, capture_output=True, text=True)
        if p.returncode != 0:
            raise RuntimeError(f"compile failed ({name}/{src_name}):\n{p.stderr[-4000:]}")
        return old_obj, new_obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        pairs = list(pool.map(compile_one, compile_lines))
    replaced = {old: new for old, new in pairs if old}
    if not replaced:
        raise RuntimeError(f"no sources recompiled for {name}")

    ld_tokens = shlex.split(link_line)
    if "--" in ld_tokens:
        ld = ld_tokens[ld_tokens.index("--") + 1 :]
    else:
        cc_idx = next(i for i, a in enumerate(ld_tokens) if a.endswith("/clang++"))
        ld = ld_tokens[cc_idx:]

    ld = [
        a.replace("thinlto-cache-dir=thinlto-cache", f"thinlto-cache-dir={work / 'thin-cache'}")
        for a in ld
    ]
    full_so = work / f"{name}.unstripped.so"
    ld[ld.index("-o") + 1] = str(full_so)

    # Expand @rsp file (reading from disk if retained, else reconstructing from ninja solink inputs)
    # and swap our freshly compiled object paths.
    expanded_ld = []
    for tok in ld:
        if tok.startswith("@"):
            rsp_path = out_dir / tok[1:]
            rsp_items = shlex.split(rsp_path.read_text()) if rsp_path.is_file() else solink_inputs
            expanded_ld.extend(replaced.get(item, item) for item in rsp_items)
        else:
            expanded_ld.append(replaced.get(tok, tok))

    p = subprocess.run(expanded_ld, cwd=out_dir, capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError(f"link failed ({name}):\n{p.stderr[-4000:]}")

    strip_bin = oh_root / "prebuilts/clang/ohos/linux-x86_64/llvm/bin/llvm-strip"
    out_so = out_dir_libs / lib_name
    subprocess.run([str(strip_bin), "--strip-unneeded", "-o", str(out_so), str(full_so)], check=True)
    digest = hashlib.sha256(out_so.read_bytes()).hexdigest()
    print(f"built {out_so} ({out_so.stat().st_size} bytes, {len(replaced)} sources) sha256={digest}")
    return out_so


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--oh-root", required=True, type=Path)
    p.add_argument("--patches-dir", required=True, type=Path)
    p.add_argument("--extra-patch", action="append", type=Path, default=[])
    p.add_argument("--out", required=True, type=Path)
    args = p.parse_args()

    oh_root = args.oh_root.resolve()
    out_dir = oh_root / "out/fajita"
    out_libs = args.out.resolve()
    out_libs.mkdir(parents=True, exist_ok=True)
    ninja_bin = find_ninja_bin(oh_root)

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        patched_src = apply_display_patches(
            oh_root,
            args.patches_dir.resolve(),
            td_path / "src-tree",
            extra_patches=[ep.resolve() for ep in args.extra_patch],
        )
        work_root = td_path / "work"
        for name, spec in TARGETS.items():
            rebuild_one(
                name=name,
                spec=spec,
                oh_root=oh_root,
                out_dir=out_dir,
                ninja_bin=ninja_bin,
                patched_src_root=patched_src,
                work_root=work_root,
                out_dir_libs=out_libs,
            )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
