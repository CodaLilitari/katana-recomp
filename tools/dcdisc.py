#!/usr/bin/env python3
"""Inspect a Dreamcast GD-ROM image (CHD or GDI). Read-only, standard library only.

    python tools/dcdisc.py identify  game.chd [--known known-files.json]
    python tools/dcdisc.py ls        game.chd
    python tools/dcdisc.py extract   game.chd out_dir [/1ST_READ.BIN ...]
    python tools/dcdisc.py hashes    game.chd            # TSV: lba, size, sha256, path
    python tools/dcdisc.py tracks    game.chd out_dir    # data tracks as sector files + disc.toc

`--known` takes a game project's known-files.json ({"builds": [{"name", "boot_file":
{"sha256"}}]}) and reports whether the boot executable matches one of its builds.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from chd import UnsupportedCodec  # noqa: E402
from gdrom import open_image, parse_ipbin  # noqa: E402


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def cmd_identify(args) -> int:
    with open_image(args.image) as disc:
        ip = parse_ipbin(disc.read_ipbin())
        print("Tracks:")
        for t in disc.tracks:
            kind = "audio" if t.is_audio else "data"
            print(f"  {t.number:2d}  LBA {t.lba:6d}  {t.frames:6d} frames  {kind}")
        print("IP.BIN:")
        for k, v in ip.items():
            print(f"  {k:16} {v}")
        print(f"Volume: {disc.volume_id()}")
        boot = disc.read_file("/" + ip["boot_filename"])
        digest = _sha256(boot)
        print(f"Boot file {ip['boot_filename']}: {len(boot)} bytes, sha256 {digest}")
    if not args.known:
        return 0
    with open(args.known, encoding="utf-8") as f:
        known = json.load(f)
    for build in known.get("builds", []):
        if build["boot_file"]["sha256"] == digest:
            print(f"Known build: {build['name']}")
            return 0
    print("Unknown build: its addresses will not match the project's symbol map.")
    return 1


def cmd_ls(args) -> int:
    with open_image(args.image) as disc:
        for e in disc.walk():
            if e.is_dir:
                print(f"{'':7} {'<dir>':>10}  {e.path}/")
            else:
                print(f"{e.lba:7d} {e.size:10d}  {e.path}")
    return 0


def cmd_extract(args) -> int:
    with open_image(args.image) as disc:
        wanted = {p.upper() for p in args.files} if args.files else None
        for e in disc.walk():
            if e.is_dir or (wanted and e.path.upper() not in wanted):
                continue
            dst = os.path.join(args.out, *e.path.strip("/").split("/"))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            with open(dst, "wb") as f:
                f.write(disc.read_file(e))
            print(e.path)
    return 0


def cmd_hashes(args) -> int:
    with open_image(args.image) as disc:
        print("lba\tsize\tsha256\tpath")
        for e in disc.walk():
            if not e.is_dir:
                print(f"{e.lba}\t{e.size}\t{_sha256(disc.read_file(e))}\t{e.path}")
    return 0


def cmd_tracks(args) -> int:
    """Write the disc as track files a runtime can read by sector: trackNN.iso (2048-byte
    user data) for each data track, and disc.toc listing every track. Audio tracks are
    listed but not written yet (CHD stores them FLAC-compressed)."""
    os.makedirs(args.out, exist_ok=True)
    with open_image(args.image) as disc:
        toc = ["# number type lba frames file"]
        for t in disc.tracks:
            name = "-"
            if not t.is_audio and (not args.tracks or t.number in args.tracks):
                name = f"track{t.number:02d}.iso"
                dst = os.path.join(args.out, name)
                blank = 0
                with open(dst, "wb") as f:
                    for k in range(t.frames):
                        try:
                            f.write(disc.read_sector(t.lba + k))
                        except UnsupportedCodec:
                            # a hunk shared with a neighbouring audio track can be FLAC-coded;
                            # the data sectors in it are track padding in practice
                            f.write(bytes(2048))
                            blank += 1
                        if k % 20000 == 0:
                            print(f"track {t.number}: {k}/{t.frames}", file=sys.stderr, flush=True)
                if blank:
                    toc.append(f"# track {t.number}: {blank} sectors in FLAC-coded hunks written as zeros")
            toc.append(f"{t.number} {'audio' if t.is_audio else 'data'} {t.lba} {t.frames} {name}")
        with open(os.path.join(args.out, "disc.toc"), "w") as f:
            f.write("\n".join(toc) + "\n")
    print("\n".join(toc))
    return 0


def main(argv: list[str] | None = None, default_known: str | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("identify", help="tracks, IP.BIN fields and build match")
    s.add_argument("image")
    s.add_argument("--known", default=default_known, help="a game project's known-files.json")
    s.set_defaults(func=cmd_identify)
    s = sub.add_parser("ls", help="list the file system")
    s.add_argument("image")
    s.set_defaults(func=cmd_ls)
    s = sub.add_parser("extract", help="extract files (all, or the paths given)")
    s.add_argument("image")
    s.add_argument("out")
    s.add_argument("files", nargs="*")
    s.set_defaults(func=cmd_extract)
    s = sub.add_parser("tracks", help="write data tracks as 2048-byte sector files, plus disc.toc")
    s.add_argument("image")
    s.add_argument("out")
    s.add_argument("tracks", nargs="*", type=int, help="track numbers (default: every data track)")
    s.set_defaults(func=cmd_tracks)
    s = sub.add_parser("hashes", help="SHA-256 of every file, as TSV")
    s.add_argument("image")
    s.set_defaults(func=cmd_hashes)
    args = p.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
