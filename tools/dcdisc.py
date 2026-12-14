#!/usr/bin/env python3
"""Inspect a Dreamcast GD-ROM image (CHD or GDI). Optional libFLAC for cdfl hunks.

    python tools/dcdisc.py identify  game.chd [--known known-files.json]
    python tools/dcdisc.py ls        game.chd
    python tools/dcdisc.py extract   game.chd out_dir [/1ST_READ.BIN ...]
    python tools/dcdisc.py hashes    game.chd            # TSV: lba, size, sha256, path
    python tools/dcdisc.py tracks    game.chd out_dir [--require-cdfl]    # data tracks + disc.toc
    python tools/dcdisc.py audio     game.chd out_dir [4 5 ...]          # audio tracks as trackNN.raw

`--known` takes a game project's known-files.json ({"builds": [{"name", "boot_file":
{"sha256"}}]}) and reports whether the boot executable matches one of its builds.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from chd import ChdError, MissingFlac, require_cdfl  # noqa: E402
from gdrom import ChdImage, GdRomError, open_image, parse_ipbin  # noqa: E402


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


def _unsafe_component(part: str) -> bool:
    # Reject traversal, drive names, alternate streams and Windows path aliases.
    if not part or part.endswith((".", " ")) or any(c in '\\:' or ord(c) < 32 for c in part):
        return True
    if os.name == "nt":
        return os.path.isreserved(part) if hasattr(os.path, "isreserved") else Path(part).is_reserved()
    return False


def _check_directory(path: Path) -> None:
    try:
        info = path.lstat()
    except FileNotFoundError:
        return
    if not stat.S_ISDIR(info.st_mode) or (
            os.name == "nt" and info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT):
        raise GdRomError(f"expected a plain output directory: {path}")


def _outputs(out: str, names: list[str]) -> dict[str, Path]:
    """Check the complete plan before creating directories or files."""
    root = Path(out)
    _check_directory(root)
    paths = {}
    files, dirs = set(), set()
    for name in names:
        parts = name.removeprefix("/").split("/")
        if any(_unsafe_component(part) for part in parts):
            raise GdRomError(f"unsafe disc path: {name!r}")
        dst = root
        for part in parts[:-1]:
            dst = dst / part
            if dst in files:
                raise GdRomError(f"conflicting output paths: {dst}")
            if dst not in dirs:
                _check_directory(dst)
                dirs.add(dst)
        dst = dst / parts[-1]
        if dst in files or dst in dirs or os.path.lexists(dst):
            raise GdRomError(f"output already exists or conflicts with another target: {dst}")
        files.add(dst)
        paths[name] = dst
    return paths


def cmd_extract(args) -> int:
    with open_image(args.image) as disc:
        wanted = {p.upper() for p in args.files} if args.files else None
        entries = [e for e in disc.walk() if not e.is_dir and (not wanted or e.path.upper() in wanted)]
        if wanted:
            missing = wanted.difference(e.path.upper() for e in entries)
            if missing:
                raise GdRomError(f"disc files not found: {', '.join(sorted(missing))}")
        paths = _outputs(args.out, [e.path for e in entries])
        for e in entries:
            data = disc.read_file(e)
            dst = paths[e.path]
            os.makedirs(dst.parent, exist_ok=True)
            with open(dst, "xb") as f:
                f.write(data)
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
    """Export 2048-byte data sectors and list every track in disc.toc."""
    with open_image(args.image) as disc:
        if args.require_cdfl and isinstance(disc, ChdImage) and "cdfl" in disc.chd.compressors:
            require_cdfl()  # fail before opening any output files
        names = [f"track{t.number:02d}.iso" if not t.is_audio and (not args.tracks or t.number in args.tracks)
                 else "-" for t in disc.tracks]
        paths = _outputs(args.out, ["disc.toc"] + [name for name in names if name != "-"])
        os.makedirs(args.out, exist_ok=True)
        toc = ["# number type lba frames file"]
        for t, name in zip(disc.tracks, names):
            if name != "-":
                blank = 0
                with open(paths[name], "xb") as f:
                    for k in range(t.frames):
                        try:
                            f.write(disc.read_sector(t.lba + k))
                        except MissingFlac as exc:
                            if args.require_cdfl:
                                raise
                            if not blank:
                                print(f"warning: track {t.number}: {exc}. Substituting zeros "
                                      "for unread cdfl sectors.", file=sys.stderr)
                            f.write(bytes(2048))
                            blank += 1
                        if k % 20000 == 0:
                            print(f"track {t.number}: {k}/{t.frames}", file=sys.stderr, flush=True)
                if blank:
                    toc.append(f"# track {t.number}: {blank} sectors in FLAC-coded hunks written as zeros")
            toc.append(f"{t.number} {'audio' if t.is_audio else 'data'} {t.lba} {t.frames} {name}")
        with open(paths["disc.toc"], "x") as f:
            f.write("\n".join(toc) + "\n")
    print("\n".join(toc))
    return 0


def _roughness(samples: bytes, big_endian: bool) -> int:
    """Sum of the steps between successive left samples: small for sound, large for noise."""
    order = "big" if big_endian else "little"
    total, last = 0, None
    for i in range(0, len(samples) - 1, 4):
        value = int.from_bytes(samples[i:i + 2], order, signed=True)
        if last is not None:
            total += abs(value - last)
        last = value
    return total


def cmd_audio(args) -> int:
    """Export audio tracks as trackNN.raw: 2352-byte sectors of 16-bit little-endian stereo
    at 44.1 kHz, which is what a runtime's KR_CDDA directory holds. Never commit them."""
    with open_image(args.image) as disc:
        if isinstance(disc, ChdImage) and "cdfl" in disc.chd.compressors:
            require_cdfl()                 # FLAC-coded hunks cannot be replaced by silence here
        wanted = [t for t in disc.tracks if t.is_audio and (not args.tracks or t.number in args.tracks)]
        missing = sorted(set(args.tracks) - {t.number for t in wanted})
        if missing or not wanted:
            raise GdRomError(f"not audio tracks of this disc: {missing}" if missing else "the disc has no audio tracks")
        paths = _outputs(args.out, [f"track{t.number:02d}.raw" for t in wanted])
        os.makedirs(args.out, exist_ok=True)
        print("# number lba frames seconds peak sha256 file")
        for t in wanted:
            name = f"track{t.number:02d}.raw"
            digest, peak, straight, swapped = hashlib.sha256(), 0, 0, 0
            with open(paths[name], "xb") as f:
                for k in range(t.frames):
                    sector = disc.read_audio_sector(t.lba + k)
                    f.write(sector)
                    digest.update(sector)
                    if k % 64 == 0:        # a sample of the track is enough for both checks
                        straight += _roughness(sector, False)
                        swapped += _roughness(sector, True)
                        for i in range(0, 2352, 2):
                            peak = max(peak, abs(int.from_bytes(sector[i:i + 2], "little", signed=True)))
                    if k % 5000 == 0:
                        print(f"track {t.number}: {k}/{t.frames}", file=sys.stderr, flush=True)
            if straight > swapped:
                raise GdRomError(f"track {t.number} reads as noise in the byte order written, and as sound in the "
                                 f"other ({straight} against {swapped}). The export is wrong: delete {paths[name]}")
            print(f"{t.number} {t.lba} {t.frames} {t.frames / 75:.2f} {peak} {digest.hexdigest()} {name}")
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
    s.add_argument("--require-cdfl", action="store_true",
                   help="require libFLAC for CHDs declaring cdfl and forbid zero substitution")
    s.set_defaults(func=cmd_tracks)
    s = sub.add_parser("audio", help="write audio tracks as raw 16-bit little-endian stereo, 2352 bytes a sector")
    s.add_argument("image")
    s.add_argument("out")
    s.add_argument("tracks", nargs="*", type=int, help="track numbers (default: every audio track)")
    s.set_defaults(func=cmd_audio)
    s = sub.add_parser("hashes", help="SHA-256 of every file, as TSV")
    s.add_argument("image")
    s.set_defaults(func=cmd_hashes)
    args = p.parse_args(argv)
    try:
        return args.func(args)
    except (ChdError, GdRomError, OSError) as exc:
        p.error(str(exc))


if __name__ == "__main__":
    sys.exit(main())
