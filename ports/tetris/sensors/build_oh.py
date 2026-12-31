#!/usr/bin/env python3
"""Build libhdi_sensor_impl.z.so for CMF Phone 1 (tetris) outside the OH7 tree.

Usage: OH_ROOT=/path/to/oh/src python3 build_oh.py
"""
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TREE = Path(os.environ.get("OH_ROOT") or sys.exit("OH_ROOT is not set"))
OUT = TREE / "out/fajita"
CLANG = "../../prebuilts/clang/ohos/linux-x86_64/llvm/bin/"
RT = "../../prebuilts/clang/ohos/linux-x86_64/llvm/lib/clang/15.0.4/lib/aarch64-linux-ohos/"
MUSL = "obj/third_party/musl/usr/lib/aarch64-linux-ohos/"
VDI_NINJA = "obj/drivers/peripheral/sensor/hdi_impl/libhdi_sensor_impl.ninja"

DROP = re.compile(
    r"^(-flto(=.*)?|-fsplit-lto-unit|-f(no-)?sanitize.*|-ftrap-function=.*|-fcfi-trap-function=.*"
    r"|-Werror|-Wl,--lto-O0|-Wl,--thinlto.*|-Wl,--version-script=.*cfi.*)$"
)


def flags(text: str) -> list[str]:
    return [f for f in shlex.split(text) if not DROP.match(f)]


def ninja_vars(name: str) -> dict[str, str]:
    v: dict[str, str] = {}
    for line in (OUT / name).read_text().splitlines():
        m = re.match(r"^\s*(\w+) = (.*)$", line)
        if m and m[1] not in v:
            v[m[1]] = m[2]
        if line.startswith("build ") and ": solink " in line:
            v["_link"] = line
    return v


def main() -> int:
    v = ninja_vars(VDI_NINJA)
    obj = HERE / "obj/tetris_sensor_vdi.o"
    obj.parent.mkdir(parents=True, exist_ok=True)
    cc_cmd = (
        [CLANG + "clang++"]
        + shlex.split(v["defines"])
        + shlex.split(v["include_dirs"])
        + flags(v["cflags"])
        + flags(v["cflags_cc"])
        + ["-c", str(HERE / "tetris_sensor_vdi.cpp"), "-o", str(obj)]
    )
    subprocess.run(cc_cmd, cwd=OUT, check=True)

    inputs = v["_link"].split(": solink ", 1)[1].split(" | ")[0].split(" || ")[0].split()
    libs = [i for i in inputs if not i.endswith(".o") and Path(i).name not in ("libhdi_sensor.z.so", "libhdi_sensor_impl.z.so")]

    out_dir = HERE / "out"
    out_dir.mkdir(exist_ok=True)
    full = out_dir / "libhdi_sensor_impl.unstripped.so"
    final = out_dir / "libhdi_sensor_impl.z.so"
    ld_cmd = (
        [CLANG + "clang++", "-shared"]
        + flags(v["ldflags"])
        + ["-o", str(full), str(obj)]
        + libs
        + [MUSL + "crti.o", RT + "clang_rt.crtbegin.o"]
        + shlex.split(v["libs"])
        + [MUSL + "crtn.o", RT + "clang_rt.crtend.o", "-Wl,-soname=libhdi_sensor_impl.z.so"]
    )
    subprocess.run(ld_cmd, cwd=OUT, check=True)
    subprocess.run([CLANG + "llvm-strip", "--strip-unneeded", "-o", str(final), str(full)], cwd=OUT, check=True)
    full.unlink(missing_ok=True)
    print("built", final, final.stat().st_size)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
