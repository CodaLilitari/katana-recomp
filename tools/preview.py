#!/usr/bin/env python3
"""Verify up to 16 CPU previews in memory. Optionally create a new PNG outside version control."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib


ROOT = Path(__file__).resolve().parents[1]
DEMO_SHA256 = "e70e65f493f373c5d05e5211d48d5221e97efd30aeb79400eb23a2702e8be17e"
FIELDS = frozenset("""
    request cycle width height segments regions triangles sprites modifiers invalid dropped
    dual culled offscreen tested covered bad_q depth_fail alpha_fail sampled missing writes
    sorted touched nonblack rgb_fnv64
""".split())


def check_requests(requests):
    if (not 1 <= len(requests) <= 16 or
            any(type(n) is not int or not 1 <= n <= 0xffffffff for n in requests) or
            any(a >= b for a, b in zip(requests, requests[1:]))):
        raise ValueError("expected 1 to 16 increasing positive 32-bit requests")


def decode(log, payload, request):
    """Validate one trace line and its P6 stream, including RGB length and digest."""
    return decode_many(log, payload, [request])[0]


def decode_many(log, payload, requests):
    """Verify a whole batch before returning any images. P6 pixel data is binary."""
    check_requests(requests)
    prefix = "katana-recomp: preview "
    lines = [s[len(prefix):] for s in log.splitlines() if s.startswith(prefix)]
    if len(lines) != len(requests):
        raise ValueError(f"expected {len(requests)} previews, found {len(lines)}")
    frames = []
    offset = 0
    for line, request in zip(lines, requests):
        fields = parse_fields(line, request)
        if frames and fields["cycle"] < frames[-1][0]["cycle"]:
            raise ValueError("preview cycles out of order")
        w, h = fields["width"], fields["height"]
        header = f"P6\n{w} {h}\n255\n".encode("ascii")
        if not payload.startswith(header, offset):
            raise ValueError("invalid preview header")
        offset += len(header)
        end = offset + 3*w*h
        if end > len(payload):
            raise ValueError("short preview stream")
        rgb = payload[offset:end]
        verify_rgb(fields, rgb)
        frames.append((fields, rgb))
        offset = end
    if offset != len(payload):
        raise ValueError("trailing preview data")
    return frames


def parse_fields(line, request):
    fields = {}
    for item in line.split():
        key, _, value = item.partition("=")
        if key == "error":
            raise ValueError(f"preview failed: {value}")
        if key in fields or key not in FIELDS:
            raise ValueError(f"unexpected preview field {key}")
        if key == "rgb_fnv64" and re.fullmatch("[0-9a-f]{16}", value):
            fields[key] = value
        elif key != "rgb_fnv64" and re.fullmatch("[0-9]{1,20}", value):
            fields[key] = int(value)
        else:
            raise ValueError(f"invalid preview field {key}")
    if fields.keys() != FIELDS or fields["request"] != request or not 1 <= request <= 0xffffffff:
        raise ValueError("incomplete or mismatched preview")
    w, h = fields["width"], fields["height"]
    if not (32 <= w <= 1280 and 32 <= h <= 480 and w % 32 == h % 32 == 0):
        raise ValueError("invalid preview dimensions")
    if (not 1 <= fields["segments"] <= 8 or not 1 <= fields["regions"] <= 8192 or
            fields["covered"] > fields["tested"] or fields["sampled"] > fields["covered"] or
            fields["sorted"] > fields["writes"] or fields["nonblack"] > w*h or
            fields["touched"] > min(w*h, fields["writes"]) or
            fields["covered"] != sum(fields[k] for k in ("bad_q", "depth_fail", "alpha_fail", "missing", "writes"))):
        raise ValueError("inconsistent preview counters")

    return fields


def verify_rgb(fields, rgb):
    digest = 14695981039346656037
    for byte in rgb:
        digest = ((digest ^ byte) * 1099511628211) & 0xffffffffffffffff
    if f"{digest:016x}" != fields["rgb_fnv64"]:
        raise ValueError("preview RGB fingerprint mismatch")
    if sum(bool(r or g or b) for r, g, b in zip(rgb[::3], rgb[1::3], rgb[2::3])) != fields["nonblack"]:
        raise ValueError("preview nonblack count mismatch")
    fields["rgb_sha256"] = hashlib.sha256(rgb).hexdigest()


def destination(path, suffix=".png"):
    """Resolve an existing directory before creating a new local output."""
    path = Path(path)
    if (suffix not in (".png", ".html") or path.suffix.lower() != suffix or ":" in path.name or
            (os.name == "nt" and re.fullmatch(r"(?i)(con|prn|aux|nul|lpt\d|com\d)(?:\..*)?", path.name))):
        raise ValueError(f"choose a new {suffix} filename")
    folder = path.parent.resolve(strict=True)
    if not folder.is_dir():
        raise ValueError("output parent must be a directory")
    for start in (Path(os.path.abspath(path.parent)), folder):
        for parent in (start, *start.parents):
            if parent == ROOT or parent.name.casefold() == ".git" or os.path.lexists(parent / ".git"):
                raise ValueError("choose a preview destination outside source trees and Git checkouts")
    target = folder / path.name
    if os.path.lexists(target):
        raise FileExistsError(f"refusing to overwrite {target}")
    return target


def png_bytes(fields, rgb):
    """Encode a verified frame without any filenames or ancillary metadata."""
    def chunk(name, data):
        return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))

    w, h = fields["width"], fields["height"]
    if not (1 <= w <= 1280 and 1 <= h <= 480 and len(rgb) == w*h*3 and
            hashlib.sha256(rgb).hexdigest() == fields["rgb_sha256"]):
        raise ValueError("unverified RGB buffer")
    stride = w*3
    rows = bytearray()
    for pos in range(0, len(rgb), stride):
        row = rgb[pos:pos+stride]
        rows.append(1)  # PNG Sub filter
        rows.extend(row[:3])
        rows.extend((x-y) & 255 for x, y in zip(row[3:], row))
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def save(path, fields, rgb):
    """Create a new local PNG. Never overwrite an existing output."""
    target = destination(path)
    png = png_bytes(fields, rgb)
    with target.open("xb") as f:
        f.write(png)


def demo(cc, tmp, env):
    compiler = shutil.which(cc)
    if not compiler:
        raise ValueError(f"compiler not found: {cc}")
    runner = tmp / ("afterglow.exe" if os.name == "nt" else "afterglow")
    sources = sorted((ROOT / "runtime/src").glob("*.c")) + sorted((ROOT / "runtime/lib").glob("*.c"))
    flags = ["-std=c11", "-O1", "-DKR_TRACE", "-ffp-contract=off", "-fno-strict-aliasing",
             "-Wall", "-Wextra", "-Werror", "-I", ROOT / "runtime/include",
             "-D_CRT_SECURE_NO_WARNINGS" if os.name == "nt" else "-D_DEFAULT_SOURCE"]
    libs = [] if os.name == "nt" else ["-lm"]
    subprocess.run([Path(compiler).absolute(), *flags, ROOT / "tests/preview_demo.c",
                    *sources, *libs, "-o", runner], check=True, env=env, cwd=tmp, timeout=120)
    boot = tmp / "empty-test.bin"
    boot.write_bytes(bytes(2))
    return runner, boot


def run(args):
    if args.output:
        destination(args.output)
    requests = args.request
    check_requests(requests)
    if args.output and len(requests) != 1:
        raise ValueError("--output needs a single request")
    if not 1 <= args.cycles <= 0xffffffffffffffff or args.timeout < 1:
        raise ValueError("check the positive request number, cycle budget and timeout")
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("KR_")}
    env.update(KR_TIMEOUT=str(args.timeout), KR_CYCLES=str(args.cycles),
               KR_PREVIEW_REQUEST=",".join(map(str, requests)), KR_PREVIEW_RGB="1")
    with tempfile.TemporaryDirectory(prefix="kr-preview-") as tmp:
        if args.command == "demo":
            runner, boot = demo(args.cc, Path(tmp).resolve(), env)
            base = 0x8c010000
        else:
            runner, boot = args.runner.resolve(strict=True), args.boot.resolve(strict=True)
            base = args.base
            if not 0 <= base <= 0xffffffff:
                raise ValueError("base must be a 32-bit address")
            if args.disc:
                env["KR_DISC"] = str(args.disc.resolve(strict=True))
            if args.script:
                env["KR_MAPLE_SCRIPT"] = args.script
        result = subprocess.run([runner, boot, hex(base)], cwd=tmp, env=env,
                                capture_output=True, timeout=args.timeout + 10)
    log = result.stderr.decode("utf-8", errors="replace")
    if result.returncode or "katana-recomp: cycle target at virtual cycle " not in log:
        details = [s for s in log.splitlines() if s.startswith("katana-recomp: ")]
        rejected = [s for s in details if "preview " in s or "invalid KR_" in s]
        raise ValueError(f"runner exited {result.returncode}. " + " ".join(rejected or details[:2]))
    if "ignoring KR_MAPLE_SCRIPT" in log:
        raise ValueError("runner rejected the controller script")
    frames = decode_many(log, result.stdout, requests)
    fields, rgb = frames[0]
    if args.command == "demo" and fields["rgb_sha256"] != DEMO_SHA256:
        raise ValueError(f"Afterglow RGB differs: {fields['rgb_sha256']}")
    if args.output:
        save(args.output, fields, rgb)
    return [row for row, _ in frames]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="command", required=True)
    example = commands.add_parser("demo", help="compile and verify Afterglow without a disc")
    example.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"))
    example.set_defaults(request=[1], cycles=10000, timeout=20)
    capture = commands.add_parser("capture", help="run a trusted local trace build")
    capture.add_argument("runner", type=Path)
    capture.add_argument("boot", type=Path)
    capture.add_argument("--base", type=lambda s: int(s, 0), default=0x8c010000)
    capture.add_argument("--request", required=True, type=int, action="append",
                         help="1-based STARTRENDER number, repeat in ascending order for up to 16")
    capture.add_argument("--cycles", required=True, type=int, help="virtual cycle target")
    capture.add_argument("--disc", type=Path, help="directory containing disc.toc")
    capture.add_argument("--script", help="Maple controller input script")
    capture.add_argument("--timeout", type=int, default=60, help="runner deadline in seconds")
    for cmd in (example, capture):
        cmd.add_argument("--output", type=Path, help="optional new .png file outside any checkout")
    args = parser.parse_args(argv)
    try:
        for fields in run(args):
            print(json.dumps(fields, sort_keys=True))
    except (OSError, ValueError, subprocess.SubprocessError, OverflowError) as exc:
        print(f"preview: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
