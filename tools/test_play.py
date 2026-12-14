#!/usr/bin/env python3
"""Check the live renderer without a disc: draw the Afterglow test scene on the GPU and
compare it with the CPU preview's image (docs/images/afterglow.png).

Needs SDL3 development files, an OpenGL 3.3 driver and a display. On Linux without a
display it uses xvfb-run when that is installed (Mesa's software renderer is enough).
Exit status: 0 the images agree, 1 they differ or the run failed, 77 skipped because
SDL3 or a display is missing.
"""

import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

import play

ROOT = play.ROOT
REFERENCE = ROOT / "docs/images/afterglow.png"
TOLERANCE = 8          # per channel, out of 255
REQUIRED = 0.995       # share of pixels within the tolerance


def read_png(path):
    """Decode an 8-bit RGB, non-interlaced PNG with the standard library."""
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path} is not a PNG")
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            width, height, depth, colour, _, _, interlace = struct.unpack(">IIBBBBB", body)
            if (depth, colour, interlace) != (8, 2, 0):
                raise ValueError("expected an 8-bit RGB, non-interlaced PNG")
        elif kind == b"IDAT":
            idat += body
    raw, stride = zlib.decompress(idat), width * 3
    out, prev = bytearray(), bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - 3] if i >= 3 else 0
            b, c = prev[i], prev[i - 3] if i >= 3 else 0
            if kind == 1:
                line[i] = (line[i] + a) & 255
            elif kind == 2:
                line[i] = (line[i] + b) & 255
            elif kind == 3:
                line[i] = (line[i] + ((a + b) >> 1)) & 255
            elif kind == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        out += line
        prev = line
    return width, height, bytes(out)


def read_ppm(path):
    magic, size, _, pixels = path.read_bytes().split(b"\n", 3)
    if magic != b"P6":
        raise ValueError(f"{path} is not a binary PPM")
    width, height = map(int, size.split())
    return width, height, pixels


def compare(expected, actual):
    """Share of pixels whose channels all lie within TOLERANCE, and the largest difference."""
    if expected[:2] != actual[:2]:
        raise ValueError(f"image sizes differ: {expected[:2]} and {actual[:2]}")
    a, b = expected[2], actual[2]
    close = worst = 0
    for i in range(0, len(a), 3):
        d = max(abs(a[i] - b[i]), abs(a[i + 1] - b[i + 1]), abs(a[i + 2] - b[i + 2]))
        close += d <= TOLERANCE
        worst = max(worst, d)
    return close / (len(a) // 3), worst


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"))
    parser.add_argument("--sdl", type=Path,
                        help="an unpacked SDL3 development archive (VC or mingw) or an SDL3 install prefix")
    parser.add_argument("--pkg-config", default="pkg-config")
    parser.add_argument("--sdl-cflags")
    parser.add_argument("--sdl-libs")
    parser.add_argument("--keep", type=Path, help="existing folder outside the checkout for the GPU frame (frame.ppm)")
    args = parser.parse_args(argv)

    cc = shutil.which(args.cc)
    if not cc:
        parser.error(f"compiler not found: {args.cc!r}")
    try:
        cflags, libs, dll = play.sdl_flags(args, os.name == "nt")
    except ValueError as exc:
        print(f"skipped: {exc}")
        return 77
    wrapper = []
    if os.name != "nt" and sys.platform != "darwin" and not (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY")):
        if not shutil.which("xvfb-run"):
            print("skipped: no display and no xvfb-run")
            return 77
        wrapper = ["xvfb-run", "-a", "-s", "-screen 0 1280x960x24"]

    with tempfile.TemporaryDirectory(prefix="kr-play-test-") as tmp:
        tmp = Path(tmp).resolve()
        exe = tmp / ("afterglow_play.exe" if os.name == "nt" else "afterglow_play")
        sources = [ROOT / "tests/preview_demo.c",
                   *[p for p in sorted((ROOT / "runtime/src").glob("*.c")) if p.name != "kr_headless.c"],
                   *sorted((ROOT / "runtime/lib").glob("*.c")),
                   *sorted((ROOT / "runtime/play").glob("*.c"))]
        flags = ["-std=c11", "-O1", "-ffp-contract=off", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Werror",
                 "-I", ROOT / "runtime/include", "-I", ROOT / "runtime/src", "-I", ROOT / "runtime/play", *cflags,
                 "-D_CRT_SECURE_NO_WARNINGS" if os.name == "nt" else "-D_DEFAULT_SOURCE"]
        subprocess.run([cc, *flags, *sources, *libs, *([] if os.name == "nt" else ["-lm"]), "-o", exe],
                       check=True, cwd=tmp, timeout=300)
        if dll and dll.is_file():
            shutil.copy2(dll, tmp / dll.name)
        boot = tmp / "empty-test.bin"
        boot.write_bytes(bytes(2))
        frame = tmp / "frame.ppm"
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith("KR_")}
        result = subprocess.run([*wrapper, exe, boot, "--scale", "1", "--unthrottled", "--shot", f"1={frame}"],
                                cwd=tmp, env=env, capture_output=True, text=True, timeout=120)
        if result.returncode or not frame.is_file():
            print(result.stdout + result.stderr, file=sys.stderr)
            print(f"the play build exited with status {result.returncode}", file=sys.stderr)
            return 1
        share, worst = compare(read_png(REFERENCE), read_ppm(frame))
        if args.keep:
            shutil.copy2(frame, args.keep / "frame.ppm")
    print(f"{share:.4%} of pixels within {TOLERANCE}/255 of the CPU preview (largest difference {worst})")
    if share < REQUIRED:
        print(f"expected at least {REQUIRED:.1%}", file=sys.stderr)
        return 1
    print("Live renderer test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
