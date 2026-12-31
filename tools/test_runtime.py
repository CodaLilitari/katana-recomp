#!/usr/bin/env python3
"""Build and run the disc-free C11 tests with GCC or Clang in a temporary directory."""

import argparse
import hashlib
import io
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
CORE = ("core", "dev", "bios", "disc", "aica", "voice", "mixer", "maple", "state", "stack")
PREVIEW = ("texture", "sample", "geometry", "material", "scene", "raster", "capture")
SUITES = {
    "aica": ("aica", "voice", "mixer", "state"),
    "voice": ("voice", "mixer", "state"),
    "mixer": ("mixer", "state"),
    "mixer_hd": ("mixer", "state"),
    "maple": ("maple", "state"),
    "maple_trace": ("maple", "state"),  # the same test built as a trace build: scripts that wait for a function
    "backup": ("maple", "state"),
    "dev_rtc": ("dev", "aica", "voice", "mixer", "maple", "state"),
    "gdrom_getscd": ("disc", "mixer", "state"),
    "dev_dma": (*CORE, "texture"),
    "ocram": CORE,
    "ocram_generated": CORE,            # the same test as generated code reaches memory (kr.h)
    "ocram_near": CORE,                 # and as it does in functions that work in the cache's RAM
    "memory": CORE,
    "memory_generated": CORE,
    "memory_near": CORE,
    "texture": (*CORE, "texture"),
    "fsca": CORE,
    "integer": CORE,
    "disc_audio": CORE,
    "resume": CORE,
    "port": CORE,
    "stack": CORE,
    "sample": (*CORE, "texture", "sample"),
    "scene": ("scene",),
    "geometry": ("geometry",),
    "material": ("material",),
    "raster": (*CORE, "texture", "sample", "geometry", "material", "raster"),
    "trace": (*CORE, *PREVIEW, "boundary", "calls", "headless"),
    "files": ("disc", "mixer", "state"),
    "input": (),
    "pace": (),                         # a header of the play front end's own
    "cinema": (),                       # movie surfaces and banked 4:2:0 input, no GL context
    "sprite": (),
    "texpack": (),
    "waiting": (),                      # the page that is there while players are still to come
    "host": CORE,
    "standalone": ("core", "disc", "voice", "mixer", "maple", "state", "stack"),
    "aside": ("core", "disc", "voice", "mixer", "maple", "state", "stack", "picture"),
    "state": CORE,
    "disc_image": ("mixer", "state", "sha256"),   # includes kr_disc.c itself, built with libchdr
    "film": ("film",),                  # includes lib/kr_mpeg.c itself, for its codes
}
LIBRARIES = {"files": ("files",), "trace": ("files", "backup"), "backup": ("backup",)}   # from runtime/lib
PLAY = {"input": ("input",), "sprite": ("sprite",), "texpack": ("texpack",), "waiting": ("waiting",)}   # from runtime/play: no SDL
NATIVE = {"standalone", "aside"}     # built as native programs, without anything for recompiled code
CHD = ROOT / "third_party/libchdr"
CHD_SUITES = {"disc_image"}       # built with KR_WITH_CHD and libchdr (third_party/libchdr/README.md)


def write_disc_images(folder):
    """A small GD-ROM as a GDI and as an uncompressed CHD, plus wrong ones, for test_disc_image.c.

    Returns the SHA-256 of the boot file on it. The layout is the table at the top of the test.
    """
    folder.mkdir()
    tracks = [(1, True, 0, 30, 20), (2, False, 30, 44970, 4), (3, True, 45000, 40, 40),
              (4, False, 45040, 9, 9), (5, False, 45049, 6, 5), (6, True, 45055, 12, 12)]
    boot = bytes((i * 13 + 5) & 0xFF for i in range(5000))

    def record(name, extent, size, directory):
        """An ISO 9660 directory record (ECMA-119 9.1)."""
        body = bytes([0]) + struct.pack("<I", extent) + struct.pack(">I", extent)
        body += struct.pack("<I", size) + struct.pack(">I", size) + bytes(7)
        body += bytes([2 if directory else 0, 0, 0]) + struct.pack("<H", 1) + struct.pack(">H", 1)
        body += bytes([len(name)]) + name + (b"\0" if len(name) % 2 == 0 else b"")
        return bytes([len(body) + 1]) + body

    def user_data(lba):
        """The 2048 bytes of user data of a data sector, as the test expects them."""
        if 45000 <= lba < 45040:
            k = lba - 45000
            sector = bytearray(2048)
            if k == 0:
                sector[0:16] = b"SEGA SEGAKATANA "
                sector[0x60:0x70] = b"1ST_READ.BIN    "
            elif k == 16:
                sector[0:7] = b"\x01CD001\x01"
                sector[156:156 + 34] = record(b"\0", 45018, 2048, True)
            elif k == 17:
                sector[0:7] = b"\xffCD001\x01"
            elif k in (18, 19):
                entries = [record(b"\0", 45000 + k, 2048, True), record(b"\1", 45018, 2048, True)]
                if k == 18:
                    entries += [record(b"1ST_READ.BIN;1", 45020, 5000, False), record(b"GAME", 45019, 2048, True),
                                record(b"NOTES.;1", 45023, 3, False)]
                at = 0
                for entry in entries:
                    sector[at:at + len(entry)] = entry
                    at += len(entry)
            elif 20 <= k <= 22:
                part = boot[(k - 20) * 2048:(k - 19) * 2048]
                sector[0:len(part)] = part
            elif k == 23:
                sector[0:3] = b"hi\n"
            return bytes(sector)
        return bytes((lba * 7 + i) & 0xFF for i in range(2048))

    def raw_sector(lba):
        return b"\0" + b"\xff" * 10 + b"\0" + bytes([0, 2, 0, 1]) + user_data(lba) + bytes(288)

    def audio(number, k, big_endian=False):
        out = bytearray()
        for f in range(k * 588, (k + 1) * 588):
            left = (f * 3 + number) & 0x7FFF
            out += struct.pack(">hh" if big_endian else "<hh", left, -left)
        return bytes(out)

    # The GDI: raw data tracks but the last, which keeps only user data, and a non-ASCII name.
    names = {1: "track01.bin", 2: "track02.raw", 3: "tráck 03.bin", 4: "track04.raw", 5: "track05.raw",
             6: "track06.iso"}
    lines = []
    for number, data, lba, frames, kept in tracks:
        width = 2048 if number == 6 else 2352
        body = b"".join((user_data(lba + k) if width == 2048 else raw_sector(lba + k)) if data else audio(number, k)
                        for k in range(kept))
        (folder / names[number]).write_bytes(body)
        lines.append(f'{number} {lba} {4 if data else 0} {width} "{names[number]}" 0')
    (folder / "dísc.gdi").write_text(f"{len(tracks)}\n" + "\n".join(lines) + "\n", encoding="utf-8")

    def gdi(name, text):
        (folder / name).write_text(text, encoding="utf-8")
    rest = "\n".join(lines[2:])
    gdi("count.gdi", "6\n" + "\n".join(lines[:5]) + "\n")
    (folder / "long01.bin").write_bytes(b"".join(raw_sector(k) for k in range(40)))
    gdi("overlap.gdi", '6\n1 0 4 2352 long01.bin 0\n' + "\n".join(lines[1:]) + "\n")
    gdi("audio2048.gdi", "6\n" + lines[0] + '\n2 30 0 2048 "track02.raw" 0\n' + rest + "\n")
    gdi("missing.gdi", "6\n" + lines[0] + '\n2 30 0 2352 "gone.raw" 0\n' + rest + "\n")
    gdi("order.gdi", "6\n" + lines[1] + "\n" + lines[0] + "\n" + rest + "\n")
    (folder / "late.bin").write_bytes(b"".join(raw_sector(44990 + k) for k in range(20)))
    gdi("straddle.gdi", "2\n" + lines[0] + '\n2 44990 4 2352 late.bin 0\n')
    # Tracks 1 and 2 in one file, of different sector sizes.
    shared = b"".join(user_data(k) for k in range(20)) + b"".join(audio(2, k) for k in range(4))
    (folder / "shared.bin").write_bytes(shared)
    gdi("shared.gdi", f'6\n1 0 4 2048 shared.bin 0\n2 30 0 2352 shared.bin {20 * 2048}\n' + rest + "\n")

    # The CHD (version 5, uncompressed): every track's frames to where the next one starts,
    # each run of frames padded to a multiple of 4; a hunk of zeros is left out of the file.
    def chd(name, tag):
        frames = []
        meta = []
        for number, data, lba, count, kept in tracks:
            kind = "MODE1" if number == 6 else "MODE1_RAW" if data else "AUDIO"
            for k in range(count):
                if k >= kept:
                    frames.append(None)
                elif not data:
                    frames.append(audio(number, k, big_endian=True) + bytes(96))
                elif kind == "MODE1":
                    frames.append(user_data(lba + k) + bytes(2448 - 2048))
                else:
                    frames.append(raw_sector(lba + k) + bytes(96))
            frames += [None] * (-count % 4)
            meta.append(f"TRACK:{number} TYPE:{kind} SUBTYPE:NONE FRAMES:{count} PAD:0 PREGAP:0 "
                        f"PGTYPE:MODE1 PGSUB:NONE POSTGAP:0".encode() + b"\0")
        hunk_bytes = 8 * 2448
        hunks = [frames[i:i + 8] for i in range(0, len(frames), 8)]
        map_offset = 124
        meta_offset = map_offset + 4 * len(hunks)
        blob = bytearray()
        for i, text in enumerate(meta):
            at = meta_offset + len(blob)
            nxt = at + 16 + len(text) if i + 1 < len(meta) else 0
            blob += tag + struct.pack(">I", 0x01000000 | len(text)) + struct.pack(">Q", nxt) + text
        data_start = -(-(meta_offset + len(blob)) // hunk_bytes) * hunk_bytes
        entries, stored = [], bytearray()
        for hunk in hunks:
            if all(f is None for f in hunk):
                entries.append(0)
                continue
            entries.append((data_start + len(stored)) // hunk_bytes)
            stored += b"".join(f if f is not None else bytes(2448) for f in hunk) + bytes(2448 * (8 - len(hunk)))
        header = b"MComprHD" + struct.pack(">II", 124, 5) + bytes(16)
        header += struct.pack(">QQQII", len(frames) * 2448, map_offset, meta_offset, hunk_bytes, 2448) + bytes(60)
        body = header + b"".join(struct.pack(">I", e) for e in entries) + bytes(blob)
        (folder / name).write_bytes(body + bytes(data_start - len(body)) + bytes(stored))
    chd("disc.chd", b"CHGD")
    chd("cd.chd", b"CHT2")
    (folder / "broken.chd").write_bytes(b"MComprHD" + bytes(200))
    return hashlib.sha256(boot).hexdigest()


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
    if "katana-recomp: args " in output:
        raise RuntimeError("unexpected argument trace")
    first = ("args 8c014000 hit=1 cycle=24 pr=8c01000c "
             "r4=ffffffff r5=00000005 r6=80000001 r7=00000007")
    second = "args 8c014000 hit=2 cycle=48 pr=8c010020 r4=12345678"
    limited = check(0, first, "watch 8c014000 hits=2", KR_WATCH=watches,
                    KR_CYCLES="10000", KR_WATCH_ARGS="1")
    if limited.count("katana-recomp: args ") != 2 or second in limited:
        raise RuntimeError("argument limit must apply separately to each watch")
    check(0, first, second, KR_WATCH=watches, KR_CYCLES="10000", KR_WATCH_ARGS="64")
    for invalid in ("-1", "2.0", "65", "18446744073709551616"):
        check(2, "invalid KR_WATCH_ARGS", KR_WATCH_ARGS=invalid)
    vectors = "8c014000:r4+00000004,8c014000:8c001004"
    samples = check(0, "watch 8c014000 hits=1025", "vec 0 pc=8c014000 hit=1 cycle=24 pr=8c01000c "
                    "address=00000003 unavailable", "address=8cfffff8 unavailable",
                    KR_WATCH=watches, KR_CYCLES="100000", KR_FIXTURE_VEC="1", KR_WATCH_VEC=vectors)
    for slot in (0, 1):
        line = (f"vec {slot} pc=8c014000 hit=2 cycle=48 pr=8c010020 address=8c001004 "
                "words=3f800000,bf000000,80000000")
        if line not in samples or samples.count(f"vec {slot} pc=") != 1024:
            raise RuntimeError("invalid RAM vector sample or bound")
    for invalid in ("8c010002:8c001000", "8c014000:8cfffff8", "8c014000:005f6900", "8c014000:8c000001",
                    "8c014000:r4+1", "8c014000:r4+01000000", vectors + ",", vectors + "," + vectors,
                    ",".join(f"8c014000:8c00{i * 4:04x}" for i in range(5))):
        check(2, "invalid KR_WATCH_VEC", KR_WATCH=watches, KR_WATCH_VEC=invalid)
    check(0, "ta_blocks=28 render_requests=0",
          "ta polygons=2 sprites=2 modifiers=2 textured=3 vertices=6 strips=2 lists=1,1,1,0,1",
          "ta orphans=1 invalid_lists=1 partial=2 reserved=1 nonfinite_xyz=1 short_strips=1 pending=1",
          "ta geometry complete_strips=1 short_one=1 short_two=0 interrupted_strips=0 dropped_vertices=0 "
          "open_vertices=0 triangle_candidates=1 nonfinite_triangles=1 zero_area_xy=0 polygon_vertices=4",
          KR_CYCLES="10000", KR_FIXTURE_TA="1")
    check(0, "yuv_textures=0 ta_blocks=56 render_requests=0",
          "ta polygons=7 sprites=0 modifiers=0 textured=4 vertices=27 strips=5 lists=1,0,0,0,0",
          "ta orphans=0 invalid_lists=0 partial=1 reserved=0 nonfinite_xyz=1 short_strips=2 pending=1",
          "ta geometry complete_strips=3 short_one=1 short_two=1 interrupted_strips=4 dropped_vertices=9 "
          "open_vertices=3 triangle_candidates=6 nonfinite_triangles=3 zero_area_xy=1 polygon_vertices=27 repeated_xy=0",
          KR_CYCLES="10000", KR_FIXTURE_GEOMETRY="1")
    check(0, "ta geometry complete_strips=5 short_one=0 short_two=0 interrupted_strips=1 dropped_vertices=3 "
          "open_vertices=0 triangle_candidates=5 nonfinite_triangles=0 zero_area_xy=5 polygon_vertices=18 repeated_xy=4",
          KR_CYCLES="10000", KR_FIXTURE_XY="1")
    check(0, "ta polygons=5 sprites=1 modifiers=1 textured=5 vertices=0 strips=0 lists=0,0,0,0,0",
          "ta orphans=0 invalid_lists=0 partial=1 reserved=0 nonfinite_xyz=0 short_strips=0 pending=1",
          "ta textures slots=8 secondary=3 bases=5 high=1 linear=2 stride=1 mip=2 vq=2 invalid_dual=1 "
          "formats=1,1,1,1,1,1,1,1", KR_CYCLES="10000", KR_FIXTURE_TEXTURE="1")
    for invalid in ("", "-1", "2", "9", "10", "on"):
        check(2, "invalid KR_TEX_PROBE", KR_TEX_PROBE=invalid)
    for options in ({}, {"KR_TEX_PROBE": "0"}):
        if "ta probe " in check(0, KR_CYCLES="10000", KR_FIXTURE_PROBE="1", **options):
            raise RuntimeError("unexpected texture reads")
    check(0, "ta probe sampled=3 differing=2 unsupported=2 unavailable=1",
          KR_CYCLES="10000", KR_TEX_PROBE="1", KR_FIXTURE_PROBE="1")
    if "sq pc=" in check(0, KR_CYCLES="10000", KR_FIXTURE_SQ="1"):
        raise RuntimeError("unexpected store queue logging")
    check(0, "sq pc=8c011000 low=0c000000 high=0c000040 q0=2 q1=2",
          "sq pc=8c011000 low=0c800000 high=0c800000 q0=1 q1=0",
          "sq pc=8c011200 low=0c000040 high=0c000040 q0=1 q1=0", "sq untracked=1\n",
          KR_CYCLES="10000", KR_FIXTURE_SQ="1", KR_LOG_SQ="1")
    for invalid in ("-1", "1s", "18446744073709551616"):
        check(2, "invalid KR_TIMEOUT or KR_CYCLES", KR_CYCLES=invalid)
    for invalid in ("8C010001", "8C010000,", "8C010000,8c010000", "X", "8C01",
                    ",".join(f"{i * 2:08x}" for i in range(33))):
        check(2, "invalid KR_WATCH", KR_WATCH=invalid)
    check_boundary(check)
    check_calls(check)
    check_audio(check, Path(tmp))
    check_preview(exe, image, tmp, env)
    check(1, "could not open the disc", KR_DISC=str(Path(tmp) / "missing"))
    image.write_bytes(b"")
    check(1, "empty, unreadable or oversized")
    print("Headless trace tests passed")


def check_audio(check, tmp):
    """KR_AUDIO writes a WAV of the mixed sound and a digest of its samples; here, of silence."""
    wav = tmp / "sound.wav"
    report = check(0, "katana-recomp: audio frames=", KR_CYCLES="100000", KR_AUDIO=str(wav))
    cycle = int(re.search(r"cycle target at virtual cycle (\d+)", report).group(1))
    frames = cycle * 44100 // 200_000_000
    digest = 14695981039346656037
    for _ in range(4 * frames):
        digest = (digest * 1099511628211) & 0xFFFFFFFFFFFFFFFF      # XOR with a zero byte changes nothing
    if frames < 20 or f"audio frames={frames} peak=0 fnv64={digest:016x}\n" not in report:
        raise RuntimeError(f"unexpected audio report for {frames} frames: {report}")
    data = wav.read_bytes()
    header = struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + 4 * frames, b"WAVE", b"fmt ", 16, 1, 2, 44100,
                         176400, 4, 16, b"data", 4 * frames)
    if data != header + bytes(4 * frames):
        raise RuntimeError("the WAV file is not 16-bit stereo silence of the reported length")
    check(2, "invalid KR_AUDIO", KR_AUDIO=str(wav))                 # never overwrite
    ramped = check(0, " ramp=88\n", KR_CYCLES="100000", KR_AUDIO=str(tmp / "ramped.wav"), KR_AUDIO_RAMP="88")
    if f"peak=0 fnv64={digest:016x} ramp=88\n" not in ramped:      # silence is silence at any ramp
        raise RuntimeError(f"unexpected audio report with a ramp: {ramped}")
    for bad in ("", "x", "88 ", "4411", "-1"):
        check(2, "KR_AUDIO_RAMP", KR_AUDIO=str(tmp / "refused.wav"), KR_AUDIO_RAMP=bad)
    if (tmp / "refused.wav").exists():
        raise RuntimeError("a refused ramp setting still created the WAV file")
    check(2, "invalid KR_AUDIO", KR_AUDIO="")
    check(2, "invalid KR_AUDIO", KR_AUDIO=str(tmp / "missing" / "sound.wav"))
    if "audio frames" in check(0, KR_CYCLES="10000"):
        raise RuntimeError("audio should be opt-in")


def check_boundary(check):
    """The library-boundary profile: calls, a stub's target, callbacks, direct accesses, interrupts."""
    game = "8c020000:8c030000"
    none = "tail=00000000 via=00000000"
    report = check(
        0, f"boundary range={game} entries=6 dropped=0 overflow=0 interrupts=2 unfinished=0",
        "boundary call 8c012000 calls=1 irq=0 callers=1 tail=8c012800 via=00000000 devices=-",
        'boundary   sample 8c012000 pr=8c020010 r4=8c001000"FILE.BIN" r5=',
        "boundary call 8c012800 calls=1 irq=0 callers=1 tail=00000000 via=8c012000 "
        "devices=gdrom-call:1,gdrom-sectors:5,timer:1",
        f"boundary call 8c014000 calls=1 irq=0 callers=1 {none} devices=-",
        f"boundary callback 8c020000 calls=1 irq=0 callers=1 {none} devices=-",
        f"boundary callback 8c021000 calls=1 irq=1 callers=1 {none} devices=-",
        f"boundary direct 8c020000 calls=2 irq=0 callers=0 {none} devices=pvr:1,ta-poly:1",
        "boundary interrupt devices=maple:1", "boundary unowned devices=-",
        KR_CYCLES="10000", KR_FIXTURE_BOUNDARY="1", KR_BOUNDARY=game)
    if "boundary call 8c013000" in report or "boundary call 8c010000" in report:
        raise RuntimeError("calls inside a library are not boundary calls")
    plain = check(0, KR_CYCLES="10000", KR_FIXTURE_BOUNDARY="1")
    if "boundary" in plain:
        raise RuntimeError("the boundary profile should be opt-in")
    for invalid in ("", "8c020000", "8c020000:", ":8c030000", "8c030000:8c020000", "8c020001:8c030000",
                    "8c020000:8c030000:1", "8c020000:100000000", "x:y"):
        check(2, "invalid KR_BOUNDARY", KR_BOUNDARY=invalid)


def check_calls(check):
    """KR_CALLS logs chosen functions: arguments going in, R0 coming out, a stub and its target as one call."""
    report = check(0, "katana-recomp: calls 8c012000 count=2", "katana-recomp: calls 8c013000 count=1",
                   KR_CYCLES="10000", KR_FIXTURE_BOUNDARY="1", KR_CALLS="8c012000,8c013000")
    lines = [re.sub(r" cycle=\d+", "", line) for line in report.splitlines() if line.startswith("calls:")]
    expected = ['calls: #1 call 8c012000 pr=8c020010 r4=8c001000"FILE.BIN"',     # the stub, with the name it was given
                "calls: #2 call 8c013000 pr=8c012810",                           # called by the stub's target
                "calls: #2 ret  8c013000", "calls: #1 ret  8c012000",            # the target's return ends the stub's call
                "calls: #3 call 8c012000 pr=8c011810", "calls: #3 ret  8c012000"]   # from interrupt work
    if len(lines) != len(expected) or any(not line.startswith(want) for line, want in zip(lines, expected)):
        raise RuntimeError(f"unexpected call log: {lines}")
    twice = check(0, KR_CYCLES="10000", KR_FIXTURE_BOUNDARY="1", KR_CALLS="8c014000")
    if twice.count(" call 8c014000 ") != 3 or twice.count("pr=8c020040") != 1:   # once in the fixture, though it is
        raise RuntimeError("a function entered twice after an interrupt is one call")   # entered twice there
    limited = check(0, "katana-recomp: calls 8c012000 count=2", KR_CYCLES="10000", KR_FIXTURE_BOUNDARY="1",
                    KR_CALLS="8c012000", KR_CALLS_LIMIT="1")
    if sum(line.startswith("calls:") for line in limited.splitlines()) != 2:
        raise RuntimeError("the line limit should leave one call and its return")
    if "calls" in check(0, KR_CYCLES="10000", KR_FIXTURE_BOUNDARY="1"):
        raise RuntimeError("the call log should be opt-in")
    for invalid in ("", "8c012001", "8c012000,", "8c012000,8c012000", "x", "100000000"):
        check(2, "invalid KR_CALLS", KR_CALLS=invalid)
    check(2, "invalid KR_CALLS", KR_CALLS="8c012000", KR_CALLS_LIMIT="many")


def check_preview(exe, image, tmp, env):
    def run(status, **opts):
        settings = dict(env, KR_FIXTURE_PREVIEW="1", KR_CYCLES="10000")
        settings.update(opts)
        p = subprocess.run([exe, image], cwd=tmp, env=settings, capture_output=True, timeout=10)
        trace = p.stderr.decode("utf-8").splitlines()
        if p.returncode != status or (p.stdout and (status or opts.get("KR_PREVIEW_RGB") != "1")):
            raise RuntimeError(f"unexpected preview {p.returncode}, {len(p.stdout)} bytes: {trace}")
        return trace, p.stdout

    plain, _ = run(0)
    if any("preview " in line for line in plain):
        raise RuntimeError("preview should be opt-in")
    singles, images = [], []
    for request, color in (("1", b"\x0a\x1a\x0d"), ("2", b"\x00\xff\x00")):
        rgb = color * 1024
        digest = 14695981039346656037
        for byte in rgb:
            digest = ((digest ^ byte) * 1099511628211) & 0xffffffffffffffff
        trace, data = run(0, KR_PREVIEW_REQUEST=request, KR_PREVIEW_RGB="1")
        if data != b"P6\n32 32\n255\n" + rgb or trace != run(0, KR_PREVIEW_REQUEST=request)[0]:
            raise RuntimeError(f"incorrect binary output for request {request}: {trace}")
        rows = [line for line in trace if line.startswith("katana-recomp: preview ")]
        if (len(rows) != 1 or f"request={request} " not in rows[0] or
                "triangles=4 sprites=1 " not in rows[0] or
                f"alpha_fail={1024 if request == '1' else 0} " not in rows[0] or
                not rows[0].endswith(f"touched=1024 nonblack=1024 rgb_fnv64={digest:016x}") or
                [line for line in trace if line != rows[0]] != plain):
            raise RuntimeError(f"preview changed the trace or reported incorrect counts: {trace}")
        singles.extend(rows)
        images.append(data)
    both, payload = run(0, KR_PREVIEW_REQUEST="1,2", KR_PREVIEW_RGB="1")
    if (both != run(0, KR_PREVIEW_REQUEST="1,2")[0] or payload != b"".join(images) or
            [line for line in both if line in singles] != singles or
            [line for line in both if line not in singles] != plain):
        raise RuntimeError(f"batch differs from independent previews: {both}")
    switch = dict(KR_PREVIEW_RGB="1", KR_FIXTURE_SWITCH="1")
    _, blue = run(0, KR_PREVIEW_REQUEST="2", **switch)
    _, swapped = run(0, KR_PREVIEW_REQUEST="1,2", **switch)
    if blue != b"P6\n32 32\n255\n" + b"\x00\x00\xff" * 1024 or swapped != images[0] + blue:
        raise RuntimeError("overlapping submissions differ in a batch")
    for opts, reason in ((dict(KR_PREVIEW_REQUEST="3"), "not_reached"),
                         (dict(KR_PREVIEW_REQUEST="1,3"), "not_reached"),
                         (dict(KR_PREVIEW_REQUEST="1,2", KR_FIXTURE_PARTIAL="1"), "invalid_parameter"),
                         (dict(KR_PREVIEW_REQUEST="1", KR_FIXTURE_BAD_GRID="1"), "tile_grid"),
                         (dict(KR_PREVIEW_REQUEST="1", KR_FIXTURE_PARTIAL="1"), "invalid_parameter")):
        lines, _ = run(4, KR_PREVIEW_RGB="1", **opts)
        if not any(line.endswith(f" error={reason}") for line in lines):
            raise RuntimeError(f"wrong preview error: {lines}")
    run(4, KR_PREVIEW_REQUEST=",".join(map(str, range(1, 17))))
    for value in ("", "0", "4294967296", "-1", "1s", "1,0", "2,1", "1,1", "1,2,",
                  ",1", "1,,2", "1, 2", "1,4294967296", ",".join(map(str, range(1, 18)))):
        run(2, KR_PREVIEW_REQUEST=value)
    run(2, KR_PREVIEW_RGB="1")
    run(2, KR_PREVIEW_REQUEST="1", KR_PREVIEW_RGB="2")
    if os.name == "posix":
        read, write = os.pipe()
        os.close(read)
        with os.fdopen(write, "wb") as closed:
            settings = dict(env, KR_FIXTURE_PREVIEW="1", KR_CYCLES="10000",
                            KR_PREVIEW_REQUEST="1", KR_PREVIEW_RGB="1")
            result = subprocess.run([exe, image], cwd=tmp, env=settings, stdout=closed,
                                    stderr=subprocess.PIPE, timeout=10)
        if result.returncode != 4 or b"error=output" not in result.stderr:
            raise RuntimeError("closed preview pipe was not reported")


def check_toolchain(cc, tmp, env):
    """Compile and execute our own two functions through the normal build helper."""
    boot = Path(tmp) / "branch test.bin"
    boot.write_bytes(struct.pack("<19H",
                                 0xE403,  # +00 mov #3,r4
                                 0xD506,  # +02 mov.l @(6,pc),r5 (literal at +1c)
                                 0xB00C,  # +04 bsr sub
                                 0x072A,  # +06 sts pr,r7
                                 0xD103,  # +08 mov.l @(3,pc),r1 (sub address at +18)
                                 0x410B,  # +0a jsr @r1
                                 0x072A,  # +0c sts pr,r7
                                 0xE10C,  # +0e mov #12,r1
                                 0x0103,  # +10 bsrf r1
                                 0x072A,  # +12 sts pr,r7
                                 0xAFF6,  # +14 bra back to +04
                                 0x7601,  # +16 add #1,r6
                                 0x2020, 0x8C01, 0x5678, 0x1234,
                                 0x7401,  # +20 sub: add #1,r4
                                 0x000B,  # +22 rts
                                 0x7402))  # +24 add #2,r4
    # Move away from the default base and force separate translation units.
    opts = dict(KR_WATCH="8c012000,8c012020", KR_WATCH_ARGS="4", KR_CYCLES="25000", KR_TIMEOUT="10")
    result = subprocess.run([sys.executable, "-I", "-B", ROOT / "tools/headless.py", boot,
                             "--cc", cc, "--base", "0x8c012000", "--per-file", "1", "--jobs", "2",
                             "--scratch", tmp, "--discard-intermediates", "--run-timeout", "20"],
                            cwd=tmp, capture_output=True, text=True, env={**env, **opts}, timeout=180)
    log = result.stdout + result.stderr
    if result.returncode or "cycle target at virtual cycle" not in log:
        raise RuntimeError(f"synthetic program did not reach its cycle target ({result.returncode})\n{log[:2000]}")
    samples = re.findall(r"args 8c012020 hit=(\d+) cycle=\d+ pr=([0-9a-f]+) "
                         r"r4=([0-9a-f]+) r5=([0-9a-f]+) r6=([0-9a-f]+) r7=([0-9a-f]+)", log)
    returns = ("8c012008", "8c01200e", "8c012014", "8c012008")
    expected = [(str(i + 1), pr, f"{3 * (i + 1):08x}", "12345678", f"{i // 3:08x}", pr)
                for i, pr in enumerate(returns)]
    if samples != expected or not re.search(r"watch 8c012000 hits=1\b", log):
        raise RuntimeError(f"wrong synthetic entry or register sequence: {samples!r}")
    builds = list(Path(tmp).glob("kr-headless-*"))
    runner = "kr_headless.exe" if os.name == "nt" else "kr_headless"
    if len(builds) != 1 or [item.name for item in builds[0].iterdir()] != [runner]:
        raise RuntimeError("expected just the linked runner in the fresh build")
    print("SH-4 translation, link and execution test passed")

    # The same program with its subroutine replaced by a native function of the "game's".
    table = Path(tmp) / "replacements.csv"
    table.write_text("address,function\n8c012020,test_native_sub\n", encoding="ascii")
    native = Path(tmp) / "test_native.c"
    native.write_text('#include "kr/kr_lib.h"\n'
                      'void test_native_sub(kr_ctx *c) {\n'
                      '    fprintf(stderr, "native sub r4=%08x pr=%08x\\n", c->r[4], c->pr);\n'
                      '    c->r[4] += 10;\n}\n', encoding="ascii")
    result = subprocess.run([sys.executable, "-I", "-B", ROOT / "tools/headless.py", boot,
                             "--cc", cc, "--base", "0x8c012000", "--per-file", "1", "--jobs", "2",
                             "--overrides", table, "--native", native,
                             "--scratch", tmp, "--discard-intermediates", "--run-timeout", "20"],
                            cwd=tmp, capture_output=True, text=True, env={**env, **opts}, timeout=180)
    log = result.stdout + result.stderr
    calls = re.findall(r"native sub r4=([0-9a-f]+) pr=([0-9a-f]+)", log)[:4]
    if result.returncode or "cycle target at virtual cycle" not in log or \
            calls != [(f"{3 + 10 * i:08x}", pr) for i, pr in enumerate(returns)] or "args 8c012020" in log:
        raise RuntimeError(f"native replacement was not called as the function it replaces ({result.returncode})\n{log[:2000]}")
    print("Native replacement through the build helper passed")


def programs_of_tests():
    """[(bytes, address)]: the small programs in the tests of recomp/sh4"""
    from recomp.sh4 import analysis

    found, begin = {}, analysis.Binary.__init__

    def note(self, data, base):
        begin(self, data, base)
        found[bytes(data), base] = None

    with mock.patch.object(analysis.Binary, "__init__", note):
        tests = unittest.defaultTestLoader.loadTestsFromNames(("test_sh4_analysis", "test_sh4_emit"))
        said = io.StringIO()
        if not unittest.TextTestRunner(stream=said).run(tests).wasSuccessful() or len(found) < 100:
            raise RuntimeError(said.getvalue())
    return list(found)


def check_translator(cc, tmp, env, flags, libs):
    """Made-up functions by the C that tools/recompile.py writes and by the translator in the runtime (docs/translate.md)"""
    sys.path[:0] = [str(ROOT), str(ROOT / "tests")]
    import made_up
    from recomp.sh4.analysis import Binary, discover, written_literals

    folder = Path(tmp) / "translator"
    folder.mkdir()
    data, entries = made_up.executable(1, 250)
    native = {e: "native_one" for e in entries[7::23]}
    other = entries[len(entries) // 2]
    native[other] = "native_other"
    (folder / "made up.bin").write_bytes(data)
    (folder / "entries.txt").write_text("".join(f"{e:x}\n" for e in entries), encoding="ascii")
    (folder / "native.csv").write_text("address,function\n" + "".join(f"{e:08x},{f}\n" for e, f in native.items()), encoding="ascii")
    (folder / "kr_replaced.c").write_text(
        '#include "kr_translate.h"\nvoid native_one(kr_ctx *c);\nvoid native_other(kr_ctx *c);\n'
        "const kr_fn_entry kr_replaced[] = {" + ", ".join(f"{{0x{e:08x}u, {f}}}" for e, f in native.items()) +
        f"}};\nconst uint32_t kr_replaced_count = {len(native)}u;\n", encoding="ascii")
    subprocess.run([sys.executable, "-I", "-B", ROOT / "tools/recompile.py", folder / "made up.bin", "--out", folder / "generated",
                    "--per-file", "100", "--overrides", folder / "native.csv"], check=True, env=env, timeout=120, stdout=subprocess.PIPE)
    (folder / "originals.c").write_text(f'#include "funcs.h"\nconst kr_fn_entry originals[] = {{{{0x{other:08x}u, f_{other:08x}}}}};\n')
    runtime = [ROOT / "tests/translate_run.c", *(ROOT / "runtime/src" / f"kr_{m}.c" for m in CORE)]
    said = {}
    for name, sources, more in (
            ("as C", [folder / "originals.c", *sorted((folder / "generated").glob("*.c"))], ["-fno-strict-aliasing", "-w", "-I", folder / "generated"]),
            ("translated", [folder / "kr_replaced.c", *sorted((ROOT / "runtime/translate").glob("*.c"))],
             ["-fno-strict-aliasing", "-DKR_TRANSLATES", "-I", ROOT / "runtime/translate"])):
        exe = folder / (name + (".exe" if os.name == "nt" else ""))
        subprocess.run([cc, *flags, *more, *runtime, *sources, *libs, "-o", exe], check=True, cwd=folder, timeout=600)
        result = subprocess.run([exe, folder / "made up.bin", folder / "entries.txt", "1", "8", f"{entries[0]:x}", f"{other:x}"],
                                cwd=folder, env=env, capture_output=True, text=True, timeout=300)
        if result.returncode:
            raise RuntimeError(f"made-up functions {name}: {result.returncode}\n{result.stderr[-2000:]}")
        said[name] = result.stdout.splitlines()
    one, two = said["as C"], said["translated"]
    differ = [(a, b) for a, b in zip(one, two) if a != b]
    if differ or len(one) != len(two) or len(one) < 8 * len(entries):
        raise RuntimeError(f"{len(differ)} of {len(one)} and {len(two)} calls differ\n" + "\n".join(sum(differ[:4], ())))

    # Both halves of the recompiler find the same functions: in this, in some that hardly anything calls, in what the tests of
    # recomp/sh4 make up, each for something that it has to recognise, and in damaged ones, where there is no sense in what they find.
    rnd, programs = random.Random(1), [(data, made_up.BASE), *(made_up.scattered(seed) for seed in range(1000))]

    def damaged(part, base):
        part = bytearray(part)
        for _ in range(1 + len(part) // rnd.choice((30, 300))):
            part[rnd.randrange(len(part))] ^= 1 << rnd.randrange(8)
        return bytes(part), base

    for _ in range(24):
        size = rnd.choice((2, 30, 300, 3000, 12000)) + rnd.randrange(8)
        start = rnd.randrange(0, len(data) - size) & ~1
        part, base = data[start:start + size], rnd.choice((made_up.BASE + start, 0x0C010000, 0xAC010000, 0x10000))
        programs += [(part, base), damaged(part, base)]
    for part, base in programs_of_tests():
        programs += [(part, base), *(damaged(part, base) for _ in range(8))]
    (folder / "all.bin").write_bytes(b"".join(struct.pack("<II", base, len(part)) + part for part, base in programs))
    result = subprocess.run([exe, folder / "all.bin"], cwd=folder, env=env, capture_output=True, text=True, timeout=120)
    lists = result.stdout.split("executable at ")[1:]
    for number, (part, base) in enumerate(programs):
        found = discover(Binary(part, base), [base])
        lines = [f"{base:x}"]
        for entry in sorted(found.functions):
            f = found.functions[entry]
            tables = {at: (0 if len(to) == 1 else -1, to) for at, to in f.braf_targets.items()} | {
                at: (4, to) for at, (_, _, to) in f.absolute_tables.items()}
            lines.append(f"{entry:08x}" + "".join(f" {a:x}" for a in sorted(f.instrs)) + "".join(
                f" {'whole' if kind == 4 else 'table'} {at:x}" + "".join(f" {t & 0xFFFFFFFF:x}" for t in to)
                for at, (kind, to) in sorted(tables.items())))
        lines += [f"written {at:x}" for at in sorted(written_literals(found))]
        if number >= len(lists) or lists[number].splitlines() != lines:
            raise RuntimeError(f"the translator finds other functions in executable {number} of {len(programs)} at {base:x} "
                               f"({result.returncode}):\n{part[:400].hex()}")
    print(f"Translator tests passed: {len(one) - 2} calls of made-up functions, and the functions of {len(programs)} executables")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"))
    args = parser.parse_args()
    flags = ["-std=c11", "-O1", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror",
             "-I", ROOT / "runtime/include", "-I", ROOT / "runtime/src", "-I", ROOT / "runtime/play"]
    if os.name == "nt":
        flags.append("-D_CRT_SECURE_NO_WARNINGS")
    with tempfile.TemporaryDirectory(prefix="kr-tests-") as tmp:
        env = {key: value for key, value in os.environ.items() if not key.startswith("KR_")}
        for name, modules in SUITES.items():
            exe = Path(tmp) / (name + (".exe" if os.name == "nt" else ""))
            sources = [ROOT / "tests" / f"test_{re.sub('_(trace|generated|near)$', '', name)}.c"]
            sources += [ROOT / "runtime/src" / f"kr_{m}.c" for m in modules]
            sources += [ROOT / "runtime/lib" / f"kr_{m}.c" for m in LIBRARIES.get(name, ())]
            sources += [ROOT / "runtime/play" / f"kr_{m}.c" for m in PLAY.get(name, ())]
            libs = [] if os.name == "nt" else ["-lm"]
            extra = (["-DKR_TRACE"] if name in ("trace", "maple_trace") else
                     ["-DKR_TEST_GENERATED"] if name.endswith("_generated") else
                     ["-DKR_TEST_NEAR"] if name.endswith("_near") else [])
            if name in NATIVE:
                # Only the C program supplies callbacks. This link has neither
                # generated code nor the device, BIOS and sound command models.
                (Path(tmp) / "kr_bindings.inc").write_text(
                    "KR_BIND(0x8c001234u, sample_callback)\n", encoding="ascii")
                sources += sorted((ROOT / "runtime/standalone").glob("*.c"))
                extra = ["-DKR_STANDALONE", "-DKR_FRAME_CLOCK", "-I", tmp]
            if name in CHD_SUITES:
                chd = Path(tmp) / "libchdr.o"
                if not chd.exists():
                    subprocess.run([args.cc, "-std=c11", "-O1", "-w", "-D_DEFAULT_SOURCE", "-I", CHD / "include",
                                    "-I", CHD / "deps/lzma-26.02/include", "-I", CHD / "deps/miniz-3.1.2",
                                    "-I", CHD / "deps/zstd-1.6.0", "-c", CHD / "unity.c", "-o", chd],
                                   check=True, cwd=tmp, timeout=120)
                extra = ["-DKR_WITH_CHD", "-I", CHD / "include"]
                libs = [chd, *libs]
            if name == "integer":
                subprocess.run([sys.executable, "-I", "-B", ROOT / "tests/sh4_vectors.py"],
                               check=True, cwd=tmp, env=env, timeout=30)
                extra = ["-I", tmp]
            subprocess.run([args.cc, *flags, *extra, *sources, *libs, "-o", exe],
                           check=True, cwd=tmp, timeout=90)
            if name == "disc_audio":
                # One sector, two adjacent tracks, a gap and a data track.
                (Path(tmp) / "disc.toc").write_text(
                    "1 data 0 45000 -\n2 audio 45000 1 -\n3 audio 45001 74 -\n"
                    "4 audio 45100 75 -\n5 data 45175 150 -\n", encoding="ascii")
                # Audio tracks as `dcdisc.py audio` writes them, with a pattern the test knows.
                def raw(track, sectors):
                    lefts = [((n * 37 + track * 1000) % 30000) - 15000 for n in range(sectors * 588)]
                    return b"".join(struct.pack("<hh", left, -left - 1) for left in lefts)
                (Path(tmp) / "track02.raw").write_bytes(raw(2, 1))
                (Path(tmp) / "track03.raw").write_bytes(raw(3, 74))
                (Path(tmp) / "track04.raw").write_bytes(bytes(10))      # wrong size: ignored
                (Path(tmp) / "music").mkdir()
                (Path(tmp) / "music" / "track07.raw").write_bytes(raw(7, 75))
                # Reopen another disc while a PLAY result is outstanding.
                for folder, body in {
                    "second": "1 data 0 1 track01.iso\n7 audio 45000 75 -\n",
                    "empty": "# comment only\n",
                    "duplicate": "1 data 0 1 track01.iso\n1 audio 1 1 -\n",
                    "overlap": "2 audio 5 10 -\n3 audio 9 10 -\n",
                    "crossing": "3 audio 44999 2 -\n",
                    "empty_track": "3 audio 45000 0 -\n",
                    "large": "3 audio 45000 16777215 -\n",
                    "overflow": "3 audio 45000 4294967297 -\n",
                    "invalid": "3 audio 45000 -1 -\n",
                    "extra": "3 audio 45000 1 - trailing\n",
                    "high_number": "100 audio 45000 1 -\n",
                    "bad_path": "1 data 0 1 ../test.bin\n",
                    "missing_file": "3 data 45000 1 track03.iso\n",
                }.items():
                    target = Path(tmp) / folder
                    target.mkdir()
                    (target / "disc.toc").write_text(body, encoding="ascii")
                    if "track01.iso" in body:
                        (target / "track01.iso").write_bytes(b"\x5a" * 2048)
            if name == "disc_image":
                boot = write_disc_images(Path(tmp) / "images")
                subprocess.run([exe], check=True, cwd=tmp, env={**env, "KR_TEST_BOOT_SHA256": boot}, timeout=30)
            elif name == "trace":
                check_trace(exe, tmp, env)
            elif name == "files":                 # writes its own disc: keep it out of the others' way
                (Path(tmp) / "files-disc").mkdir()
                subprocess.run([exe], check=True, cwd=Path(tmp) / "files-disc", env=env, timeout=15)
            else:
                subprocess.run([exe], check=True, cwd=tmp, env=env, timeout=60)    # "stack" takes 7 s
        check_toolchain(args.cc, tmp, env)
        check_translator(args.cc, tmp, env, flags, libs)
        # Run the full synthetic scene and pin the decoded RGB, independent
        # of host-specific PNG compression or stdout redirection.
        subprocess.run([sys.executable, "-I", "-B", ROOT / "tools/preview.py", "demo", "--cc", args.cc],
                       env=env, check=True, timeout=160, stdout=subprocess.PIPE)
        print("Afterglow preview tests passed")


if __name__ == "__main__":
    main()
