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
    "trace": (*CORE, "headless"),
}


def check_trace(exe, tmp, env):
    image = Path(tmp) / "test.bin"
    image.write_bytes(b"\0\0")

    def check(code, *expected, **variables):
        result = subprocess.run([exe, image], cwd=tmp, env={**env, **variables},
                                capture_output=True, text=True, timeout=10)
        if result.returncode != code or any(item not in result.stderr for item in expected):
            raise RuntimeError(f"unexpected trace result {result.returncode}: {result.stderr}")
        return result.stderr

    watches = "8C010000,8c014000,8C018000"
    output = check(0, "cycle target at virtual cycle", "watch 8c010000 hits=1 first=0 ",
                   "watch 8c014000 hits=2 first=24 last=48 first_pr=8c01000c last_pr=8c010020",
                   "watch 8c018000 hits=0 ", "yuv_textures=0 ta_blocks=0 render_requests=0",
                   KR_WATCH=watches, KR_CYCLES="10000")
    if output != check(0, KR_WATCH=watches, KR_CYCLES="10000"):
        raise RuntimeError("non-reproducible cycle stop")
    for invalid in ("-1", "1s", "18446744073709551616"):
        check(2, "invalid KR_TIMEOUT or KR_CYCLES", KR_CYCLES=invalid)
    for invalid in ("8C010001", "8C010000,", "8C010000,8c010000", "X", "8C01",
                    ",".join(f"{i * 2:08x}" for i in range(33))):
        check(2, "invalid KR_WATCH", KR_WATCH=invalid)
    check(1, "could not open the disc", KR_DISC=str(Path(tmp) / "missing"))
    image.write_bytes(b"")
    check(1, "empty, unreadable or oversized")
    print("Headless trace tests passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"))
    args = parser.parse_args()
    flags = ["-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "runtime/include"]
    if os.name == "nt":
        flags.append("-D_CRT_SECURE_NO_WARNINGS")
    with tempfile.TemporaryDirectory(prefix="kr-tests-") as tmp:
        env = {key: value for key, value in os.environ.items() if not key.startswith("KR_")}
        for name, modules in SUITES.items():
            exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
            sources = [ROOT / "tests" / f"test_{name}.c"]
            sources += [ROOT / "runtime/src" / f"kr_{m}.c" for m in modules]
            libs = [] if os.name == "nt" else ["-lm"]
            extra = ["-DKR_TRACE"] if name == "trace" else []
            subprocess.run([args.cc, *flags, *extra, *sources, *libs, "-o", exe],
                           check=True, cwd=tmp, timeout=90)
            if name == "trace":
                check_trace(exe, tmp, env)
            else:
                subprocess.run([exe], check=True, cwd=tmp, env=env, timeout=15)


if __name__ == "__main__":
    main()
