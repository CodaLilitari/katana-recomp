#!/usr/bin/env python3
"""Build and run the disc-free C11 tests with GCC or Clang in a temporary directory."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
CORE = ("core", "dev", "bios", "disc", "aica", "maple")
SUITES = {
    "aica": ("aica",),
    "maple": ("maple",),
    "dev_rtc": ("dev", "aica", "maple"),
    "gdrom_getscd": ("disc",),
    "dev_dma": CORE,
    "resume": CORE,
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"))
    args = parser.parse_args()
    flags = ["-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "runtime/include"]
    if os.name == "nt":
        flags.append("-D_CRT_SECURE_NO_WARNINGS")
    with tempfile.TemporaryDirectory(prefix="kr-tests-") as tmp:
        for name, modules in SUITES.items():
            exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
            sources = [ROOT / "tests" / f"test_{name}.c"]
            sources += [ROOT / "runtime/src" / f"kr_{m}.c" for m in modules]
            libs = [] if os.name == "nt" else ["-lm"]
            subprocess.run([args.cc, *flags, *sources, *libs, "-o", exe], check=True, cwd=tmp)
            subprocess.run([exe], check=True, cwd=tmp)


if __name__ == "__main__":
    main()
