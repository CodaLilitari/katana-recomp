"""GD-ROM access for Dreamcast disc images: CHD (v5) and GDI. Optional libFLAC for cdfl.

A GD-ROM has a single-density area (tracks 1-2, starting at LBA 0) and a
high-density area that starts at LBA 45000 (track 3 onwards). The game's
ISO 9660 file system lives in the high-density area, with its volume descriptors at
LBA 45016, and its directory records use absolute LBAs, so files can sit in the last data
track at the outer edge of the disc.

    with open_image("game.chd") as disc:
        ip = disc.read_ipbin()
        for entry in disc.walk():
            print(entry.path, entry.lba, entry.size)
        data = disc.read_file("/1ST_READ.BIN")

All access is read-only.
"""

from __future__ import annotations

import os
import struct
from dataclasses import dataclass, field
from typing import Iterator

from chd import ChdFile, ChdError

HD_AREA_LBA = 45000
SECTOR = 2048


@dataclass
class TrackSpan:
    number: int
    lba: int             # first physical LBA
    frames: int
    is_audio: bool
    # backing store
    chd_first_frame: int = 0
    path: str = ""       # GDI track file
    sector_size: int = 2352
    file_offset: int = 0


@dataclass
class DirEntry:
    path: str
    lba: int
    size: int
    is_dir: bool
    children: list["DirEntry"] = field(default_factory=list)


class GdRomError(Exception):
    pass


class _Image:
    tracks: list[TrackSpan]
    audio_big_endian = False   # byte order of 16-bit samples as read_raw_sector returns them

    def close(self) -> None:
        pass

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    # raw access ------------------------------------------------------------
    def track_for_lba(self, lba: int) -> TrackSpan:
        for t in self.tracks:
            if t.lba <= lba < t.lba + t.frames:
                return t
        raise GdRomError(f"LBA {lba} is outside every track")

    def read_raw_sector(self, lba: int) -> bytes:
        raise NotImplementedError

    def read_sector(self, lba: int) -> bytes:
        """2048 bytes of user data from a Mode 1 sector."""
        t = self.track_for_lba(lba)
        if t.is_audio:
            raise GdRomError(f"LBA {lba} is in audio track {t.number}")
        raw = self.read_raw_sector(lba)
        if len(raw) == SECTOR:
            return raw
        return raw[16:16 + SECTOR]

    def read_sectors(self, lba: int, count: int) -> bytes:
        return b"".join(self.read_sector(lba + i) for i in range(count))

    def read_audio_sector(self, lba: int) -> bytes:
        """2352 bytes of an audio track: 588 stereo frames, 16-bit little-endian, left first."""
        t = self.track_for_lba(lba)
        if not t.is_audio:
            raise GdRomError(f"LBA {lba} is in data track {t.number}")
        raw = self.read_raw_sector(lba)
        if len(raw) != 2352:
            raise GdRomError(f"audio track {t.number} has {len(raw)}-byte sectors")
        if not self.audio_big_endian:
            return raw
        swapped = bytearray(raw)
        swapped[0::2], swapped[1::2] = raw[1::2], raw[0::2]
        return bytes(swapped)

    # boot area ------------------------------------------------------------
    def read_ipbin(self) -> bytes:
        return self.read_sectors(HD_AREA_LBA, 16)

    # ISO 9660 ---------------------------------------------------------------
    def _pvd(self) -> bytes:
        for lba in range(HD_AREA_LBA + 16, HD_AREA_LBA + 32):
            sec = self.read_sector(lba)
            if sec[1:6] == b"CD001":
                if sec[0] == 1:
                    return sec
                if sec[0] == 255:
                    break
        raise GdRomError("no ISO 9660 primary volume descriptor in the high-density area")

    def volume_id(self) -> str:
        return self._pvd()[40:72].decode("latin-1").rstrip()

    def root(self) -> DirEntry:
        pvd = self._pvd()
        rec = pvd[156:156 + 34]
        lba = struct.unpack("<I", rec[2:6])[0]
        size = struct.unpack("<I", rec[10:14])[0]
        root = DirEntry("/", lba, size, True)
        self._fill(root)
        return root

    def _fill(self, d: DirEntry) -> None:
        data = self.read_sectors(d.lba, (d.size + SECTOR - 1) // SECTOR)
        pos = 0
        while pos < d.size:
            length = data[pos]
            if length == 0:                       # records never straddle sectors
                pos = (pos // SECTOR + 1) * SECTOR
                continue
            rec = data[pos:pos + length]
            lba = struct.unpack("<I", rec[2:6])[0]
            size = struct.unpack("<I", rec[10:14])[0]
            flags = rec[25]
            name_len = rec[32]
            name = rec[33:33 + name_len]
            pos += length
            if name in (b"\x00", b"\x01"):
                continue
            text = name.decode("latin-1").split(";")[0]
            if text.endswith(".") and not flags & 2:
                text = text[:-1]
            child = DirEntry(d.path.rstrip("/") + "/" + text, lba, size, bool(flags & 2))
            if child.is_dir:
                self._fill(child)
            d.children.append(child)

    def walk(self) -> Iterator[DirEntry]:
        stack = [self.root()]
        while stack:
            d = stack.pop()
            for child in sorted(d.children, key=lambda e: e.path, reverse=True):
                yield child
                if child.is_dir:
                    stack.append(child)

    def find(self, path: str) -> DirEntry:
        want = "/" + path.strip("/").upper()
        for e in self.walk():
            if e.path.upper() == want:
                return e
        raise GdRomError(f"{path}: not found on disc")

    def read_file(self, path_or_entry) -> bytes:
        e = path_or_entry if isinstance(path_or_entry, DirEntry) else self.find(path_or_entry)
        data = self.read_sectors(e.lba, (e.size + SECTOR - 1) // SECTOR)
        return data[:e.size]


class ChdImage(_Image):
    audio_big_endian = True    # a CHD keeps CD audio with the high byte of each sample first

    def __init__(self, path: str):
        self.chd = ChdFile(path)
        try:
            self._load_tracks()
        except BaseException:
            self.chd.close()
            raise

    def _load_tracks(self) -> None:
        if not self.chd.tracks or not all(t.gdrom for t in self.chd.tracks):
            raise GdRomError("GD-ROM CHD requires CHGD metadata for every track")
        self.tracks = []
        lba = 0
        for t in self.chd.tracks:
            if t.type not in ("MODE1", "MODE1_RAW", "AUDIO"):
                raise GdRomError(f"unsupported CHD track {t.number} type {t.type!r}")
            # FRAMES includes the PAD frames chdman stores to fill the gaps
            # between tracks, so physical LBAs run on without the 4-frame padding.
            # MODE1 begins with the user bytes. Only MODE1_RAW has a 16-byte header.
            self.tracks.append(TrackSpan(t.number, lba, t.frames, t.is_audio,
                                         chd_first_frame=t.chd_first_frame,
                                         sector_size=SECTOR if t.type == "MODE1" else 2352))
            lba += t.frames

    def close(self) -> None:
        self.chd.close()

    def read_raw_sector(self, lba: int) -> bytes:
        t = self.track_for_lba(lba)
        frame = self.chd.read_frame(t.chd_first_frame + (lba - t.lba))
        return frame[:t.sector_size]


class GdiImage(_Image):
    def __init__(self, path: str):
        base = os.path.dirname(os.path.abspath(path))
        with open(path, "r", encoding="latin-1") as f:
            lines = [ln.strip() for ln in f if ln.strip()]
        try:
            count = int(lines[0])
        except (IndexError, ValueError) as exc:
            raise GdRomError("invalid GDI track count") from exc
        if not 1 <= count <= 99 or len(lines) != count + 1:
            raise GdRomError("invalid GDI track count")
        self.tracks = []
        self._files: dict[int, object] = {}
        by_file: dict[str, list[TrackSpan]] = {}
        for i, ln in enumerate(lines[1:], 1):
            try:
                n, start, control, width, name, pos = _split_gdi_line(ln)
                number, lba, ctrl, size, offset = map(int, (n, start, control, width, pos))
            except ValueError as exc:
                raise GdRomError(f"invalid GDI track entry {i}") from exc
            if not 1 <= number <= 99 or (self.tracks and number <= self.tracks[-1].number):
                raise GdRomError(f"invalid or unordered GDI track number {number}")
            if size not in (2048, 2352) or offset < 0 or lba < 0 or not 0 <= ctrl <= 15:
                raise GdRomError(f"invalid GDI parameters for track {number}")
            if not (ctrl & 4) and size != 2352:
                raise GdRomError(f"audio track {number} requires 2352-byte sectors")
            track_path = os.path.join(base, name)
            track = TrackSpan(number, lba, 0, not (ctrl & 4), path=track_path,
                              sector_size=size, file_offset=offset)
            self.tracks.append(track)
            by_file.setdefault(os.path.normcase(os.path.realpath(track_path)), []).append(track)

        # A shared file can switch sector widths. Bound each byte range by the
        # next offset in that file before converting to physical sector counts.
        for spans in by_file.values():
            end = os.path.getsize(spans[0].path)
            for track in sorted(spans, key=lambda t: t.file_offset, reverse=True):
                track.frames, remainder = divmod(end - track.file_offset, track.sector_size)
                if track.frames <= 0 or remainder:
                    raise GdRomError(f"empty or partial GDI track {track.number}")
                stop = track.lba + track.frames
                # Match the 24-bit FAD and density limits in kr_disc.c.
                if stop + 150 > 0xFFFFFF or track.lba < HD_AREA_LBA < stop:
                    raise GdRomError(f"invalid GDI track range for track {track.number}")
                end = track.file_offset
        for prev, track in zip(self.tracks, self.tracks[1:]):
            if track.lba < prev.lba + prev.frames:
                raise GdRomError(f"overlapping GDI tracks {prev.number} and {track.number}")

    def close(self) -> None:
        for f in self._files.values():
            f.close()

    def read_raw_sector(self, lba: int) -> bytes:
        t = self.track_for_lba(lba)
        f = self._files.get(t.number)
        if f is None:
            f = self._files[t.number] = open(t.path, "rb")
        f.seek(t.file_offset + (lba - t.lba) * t.sector_size)
        data = f.read(t.sector_size)
        if len(data) != t.sector_size:
            raise GdRomError(f"truncated GDI track {t.number} at LBA {lba}")
        return data


def _split_gdi_line(line: str) -> list[str]:
    out, cur, quoted = [], "", False
    for ch in line:
        if ch == '"':
            quoted = not quoted
        elif ch.isspace() and not quoted:
            if cur:
                out.append(cur)
                cur = ""
        else:
            cur += ch
    if quoted:
        raise GdRomError("unterminated quoted GDI filename")
    if cur:
        out.append(cur)
    return out


def open_image(path: str) -> _Image:
    ext = os.path.splitext(path)[1].lower()
    if ext == ".chd":
        return ChdImage(path)
    if ext == ".gdi":
        return GdiImage(path)
    raise GdRomError(f"{path}: unsupported image type (use .chd or .gdi)")


# --------------------------------------------------------------------------- IP.BIN

IPBIN_FIELDS = [
    ("hardware_id", 0x00, 16), ("maker_id", 0x10, 16), ("device_info", 0x20, 16),
    ("area_symbols", 0x30, 8), ("peripherals", 0x38, 8), ("product_number", 0x40, 10),
    ("product_version", 0x4A, 6), ("release_date", 0x50, 16), ("boot_filename", 0x60, 16),
    ("company", 0x70, 16), ("title", 0x80, 128),
]


def parse_ipbin(ip: bytes) -> dict[str, str]:
    return {name: ip[off:off + n].decode("latin-1").rstrip() for name, off, n in IPBIN_FIELDS}
