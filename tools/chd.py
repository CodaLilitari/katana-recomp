"""Read MAME CHD v5 images of CD and GD-ROM discs. Standard library only.

Written for this project from the published CHD v5 layout (header, Huffman-coded
hunk map, metadata chain, CD codecs). It covers what `chdman createcd` produces
for Dreamcast discs:

* cdlz: LZMA for the 2352-byte sector data, deflate for the subcode
* cdzl: deflate for both
* cdfl: FLAC audio. Not decoded here; reading an audio hunk raises
  UnsupportedCodec. Data tracks never use it in practice.

chdman strips the sync pattern and the P/Q parity bytes from Mode 1 sectors
whose ECC checked out, and records that in a per-hunk bitmap. `read_hunk`
restores the sync pattern always and the parity only when `regen_ecc=True`
(pure Python, slow), which is what the per-hunk CRC16 check needs. The 2048
user-data bytes of a Mode 1 sector are never affected, so file extraction
does not need it.

Usage as a library:

    with ChdFile(path) as chd:
        for track in chd.tracks: print(track)
        frame = chd.read_frame(1234)          # 2448 bytes: 2352 data + 96 subcode
"""

from __future__ import annotations

import lzma
import struct
import zlib
from dataclasses import dataclass

__all__ = ["ChdFile", "ChdError", "UnsupportedCodec", "Track", "CD_FRAME", "CD_SECTOR"]

CD_FRAME = 2448          # one stored CD frame: sector + subcode
CD_SECTOR = 2352         # raw sector
CD_SUBCODE = 96
CD_TRACK_PADDING = 4     # chdman pads every track to a multiple of 4 frames
SYNC = bytes([0x00] + [0xFF] * 10 + [0x00])

# v5 map compression types
_TYPE_0, _TYPE_1, _TYPE_2, _TYPE_3 = 0, 1, 2, 3
_NONE, _SELF, _PARENT = 4, 5, 6
_RLE_SMALL, _RLE_LARGE = 7, 8
_SELF_0, _SELF_1, _PARENT_SELF, _PARENT_0, _PARENT_1 = 9, 10, 11, 12, 13


class ChdError(Exception):
    pass


class UnsupportedCodec(ChdError):
    pass


# --------------------------------------------------------------------------- bits

class _BitReader:
    """MSB-first bit reader; reads past the end return zero bits."""

    def __init__(self, data: bytes):
        self.data = data
        self.pos = 0

    def peek(self, n: int) -> int:
        if n == 0:
            return 0
        byte = self.pos >> 3
        window = int.from_bytes(self.data[byte:byte + 8].ljust(8, b"\0"), "big")
        return (window >> (64 - (self.pos & 7) - n)) & ((1 << n) - 1)

    def read(self, n: int) -> int:
        value = self.peek(n)
        self.pos += n
        return value


class _Huffman:
    """Canonical Huffman decoder as used by the CHD v5 map (16 codes, <= 8 bits)."""

    def __init__(self, numcodes: int = 16, maxbits: int = 8):
        self.numcodes = numcodes
        self.maxbits = maxbits
        self.lookup: list[tuple[int, int]] = []

    def import_tree_rle(self, bits: _BitReader) -> None:
        numbits = 5 if self.maxbits >= 16 else (4 if self.maxbits >= 8 else 3)
        lengths: list[int] = []
        while len(lengths) < self.numcodes:
            nodebits = bits.read(numbits)
            if nodebits != 1:
                lengths.append(nodebits)
                continue
            nodebits = bits.read(numbits)          # escape
            if nodebits == 1:
                lengths.append(1)                  # a doubled 1 is a literal 1
            else:
                repeat = bits.read(numbits) + 3
                lengths.extend([nodebits] * repeat)
        if len(lengths) != self.numcodes:
            raise ChdError("bad Huffman tree in map")
        # canonical code assignment, longest codes first
        histo = [0] * 33
        for length in lengths:
            if length > self.maxbits:
                raise ChdError("Huffman code too long")
            histo[length] += 1
        start = 0
        for length in range(32, 0, -1):
            nxt = (start + histo[length]) >> 1
            if length != 1 and nxt * 2 != start + histo[length]:
                raise ChdError("inconsistent Huffman tree")
            histo[length] = start
            start = nxt
        self.lookup = [(0, 0)] * (1 << self.maxbits)
        for code, length in enumerate(lengths):
            if length == 0:
                continue
            value = histo[length]
            histo[length] += 1
            shifted = value << (self.maxbits - length)
            for i in range(1 << (self.maxbits - length)):
                self.lookup[shifted + i] = (code, length)

    def decode(self, bits: _BitReader) -> int:
        code, length = self.lookup[bits.peek(self.maxbits)]
        bits.pos += length
        return code


# --------------------------------------------------------------------------- crc / ecc

def _crc16_table() -> list[int]:
    table = []
    for i in range(256):
        crc = i << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else (crc << 1)
        table.append(crc & 0xFFFF)
    return table


_CRC16 = _crc16_table()


def crc16(data: bytes) -> int:
    """CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF), as CHD uses."""
    crc = 0xFFFF
    for b in data:
        crc = ((crc << 8) & 0xFFFF) ^ _CRC16[(crc >> 8) ^ b]
    return crc


# GF(2^8) tables for the ECMA-130 Reed-Solomon product code (P and Q parity).
_ECC_F = [0] * 256
_ECC_B = [0] * 256
for _i in range(256):
    _j = ((_i << 1) ^ (0x11D if _i & 0x80 else 0)) & 0xFF
    _ECC_F[_i] = _j
    _ECC_B[_i ^ _j] = _i


def _ecc_block(sector: bytearray, major_count: int, minor_count: int,
               major_mult: int, minor_inc: int, dest: int) -> None:
    src = 12  # parity covers the header onwards
    size = major_count * minor_count
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        a = b = 0
        for _ in range(minor_count):
            t = sector[src + index]
            index += minor_inc
            if index >= size:
                index -= size
            a ^= t
            b ^= t
            a = _ECC_F[a]
        a = _ECC_B[_ECC_F[a] ^ b]
        sector[dest + major] = a
        sector[dest + major + major_count] = a ^ b


def ecc_generate(sector: bytearray) -> None:
    """Fill in the P and Q parity of a Mode 1 sector (bytes 2076..2351)."""
    _ecc_block(sector, 86, 24, 2, 86, 0x81C)
    _ecc_block(sector, 52, 43, 86, 88, 0x8C8)


# --------------------------------------------------------------------------- codecs

def _inflate(data: bytes, outlen: int) -> bytes:
    d = zlib.decompressobj(-15)
    out = d.decompress(data, outlen)
    if len(out) < outlen:
        out += d.flush()
    if len(out) != outlen:
        raise ChdError(f"deflate produced {len(out)} of {outlen} bytes")
    return out


def _unlzma(data: bytes, outlen: int) -> bytes:
    # chdman writes raw LZMA (lc=3 lp=0 pb=2, no end marker) with a dictionary
    # no larger than the hunk; any larger dictionary decodes the same stream.
    d = lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[{
        "id": lzma.FILTER_LZMA1, "dict_size": 1 << 20, "lc": 3, "lp": 0, "pb": 2}])
    out = d.decompress(data, max_length=outlen)
    if len(out) != outlen:
        raise ChdError(f"LZMA produced {len(out)} of {outlen} bytes")
    return out


# --------------------------------------------------------------------------- model

@dataclass
class Track:
    number: int            # 1-based track number
    type: str              # MODE1_RAW, AUDIO, MODE1, ...
    frames: int            # frames stored for this track (pregap included when stored)
    pad: int
    pregap: int
    pgtype: str
    postgap: int
    chd_first_frame: int   # index of this track's first stored frame in the CHD
    gdrom: bool = False

    @property
    def is_audio(self) -> bool:
        return self.type == "AUDIO"


class ChdFile:
    def __init__(self, path: str):
        self.path = path
        self.f = open(path, "rb")
        hdr = self.f.read(124)
        if hdr[:8] != b"MComprHD":
            raise ChdError("not a CHD file")
        length, version = struct.unpack(">II", hdr[8:16])
        if version != 5:
            raise ChdError(f"CHD version {version} not supported (need v5)")
        self.compressors = [hdr[16 + 4 * i:20 + 4 * i].decode("latin-1") for i in range(4)]
        (self.logical_bytes, self.map_offset, self.meta_offset) = struct.unpack(">QQQ", hdr[32:56])
        self.hunk_bytes, self.unit_bytes = struct.unpack(">II", hdr[56:64])
        self.raw_sha1 = hdr[64:84].hex()
        self.sha1 = hdr[84:104].hex()
        self.parent_sha1 = hdr[104:124].hex()
        if int(self.parent_sha1, 16):
            raise ChdError("CHDs with a parent are not supported")
        self.hunk_count = (self.logical_bytes + self.hunk_bytes - 1) // self.hunk_bytes
        self.frames_per_hunk = self.hunk_bytes // CD_FRAME
        self._map: list[tuple[int, int, int, int]] = []   # (type, length, offset, crc)
        self._read_map()
        self.metadata = self._read_metadata()
        self.tracks = self._parse_tracks()
        self._cache: dict[int, bytes] = {}

    # context manager -------------------------------------------------------
    def close(self) -> None:
        self.f.close()

    def __enter__(self) -> "ChdFile":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    # map ------------------------------------------------------------------
    def _read_map(self) -> None:
        self.f.seek(self.map_offset)
        raw = self.f.read(16)
        mapbytes = struct.unpack(">I", raw[0:4])[0]
        firstoffs = int.from_bytes(raw[4:10], "big")
        mapcrc = struct.unpack(">H", raw[10:12])[0]
        lengthbits, selfbits, parentbits = raw[12], raw[13], raw[14]
        bits = _BitReader(self.f.read(mapbytes))

        huff = _Huffman(16, 8)
        huff.import_tree_rle(bits)
        types: list[int] = []
        last = 0
        repeat = 0
        for _ in range(self.hunk_count):
            if repeat > 0:
                types.append(last)
                repeat -= 1
                continue
            val = huff.decode(bits)
            if val == _RLE_SMALL:
                types.append(last)
                repeat = 2 + huff.decode(bits)
            elif val == _RLE_LARGE:
                types.append(last)
                repeat = 2 + 16 + (huff.decode(bits) << 4)
                repeat += huff.decode(bits)
            else:
                types.append(val)
                last = val

        cur = firstoffs
        last_self = 0
        last_parent = 0
        rawmap = bytearray()
        for hunk, t in enumerate(types):
            offset, length, crc = cur, 0, 0
            if t in (_TYPE_0, _TYPE_1, _TYPE_2, _TYPE_3):
                length = bits.read(lengthbits)
                cur += length
                crc = bits.read(16)
            elif t == _NONE:
                length = self.hunk_bytes
                cur += length
                crc = bits.read(16)
            elif t == _SELF:
                offset = last_self = bits.read(selfbits)
            elif t == _PARENT:
                offset = last_parent = bits.read(parentbits)
            elif t in (_SELF_0, _SELF_1):
                if t == _SELF_1:
                    last_self += 1
                t = _SELF
                offset = last_self
            elif t == _PARENT_SELF:
                t = _PARENT
                offset = last_parent = hunk * self.hunk_bytes // self.unit_bytes
            elif t in (_PARENT_0, _PARENT_1):
                if t == _PARENT_1:
                    last_parent += self.hunk_bytes // self.unit_bytes
                t = _PARENT
                offset = last_parent
            else:
                raise ChdError(f"bad map entry type {t}")
            self._map.append((t, length, offset, crc))
            rawmap += bytes([t]) + length.to_bytes(3, "big") + offset.to_bytes(6, "big") + crc.to_bytes(2, "big")
        if crc16(bytes(rawmap)) != mapcrc:
            raise ChdError("hunk map CRC mismatch")

    # metadata ---------------------------------------------------------------
    def _read_metadata(self) -> list[tuple[str, bytes]]:
        entries = []
        offset = self.meta_offset
        seen = set()
        while offset and offset not in seen:
            seen.add(offset)
            self.f.seek(offset)
            raw = self.f.read(16)
            tag = raw[0:4].decode("latin-1")
            length = int.from_bytes(raw[5:8], "big")
            nxt = struct.unpack(">Q", raw[8:16])[0]
            entries.append((tag, self.f.read(length)))
            offset = nxt
        return entries

    def _parse_tracks(self) -> list[Track]:
        tracks: list[Track] = []
        chd_frame = 0
        for tag, data in self.metadata:
            if tag not in ("CHGD", "CHT2", "CHTR"):
                continue
            text = data.rstrip(b"\0").decode("latin-1")
            fields = dict(item.split(":", 1) for item in text.split() if ":" in item)
            frames = int(fields.get("FRAMES", 0))
            track = Track(
                number=int(fields["TRACK"]),
                type=fields.get("TYPE", "?"),
                frames=frames,
                pad=int(fields.get("PAD", 0)),
                pregap=int(fields.get("PREGAP", 0)),
                pgtype=fields.get("PGTYPE", ""),
                postgap=int(fields.get("POSTGAP", 0)),
                chd_first_frame=chd_frame,
                gdrom=(tag == "CHGD"),
            )
            tracks.append(track)
            padded = (frames + CD_TRACK_PADDING - 1) // CD_TRACK_PADDING * CD_TRACK_PADDING
            chd_frame += padded
        tracks.sort(key=lambda t: t.number)
        return tracks

    # hunks and frames -------------------------------------------------------
    def hunk_info(self, hunk: int) -> tuple[str, int, int, int]:
        t, length, offset, crc = self._map[hunk]
        name = self.compressors[t] if t < 4 else {4: "none", 5: "self", 6: "parent"}[t]
        return name, length, offset, crc

    def read_hunk(self, hunk: int, regen_ecc: bool = False, verify: bool = False) -> bytes:
        if not regen_ecc and not verify and hunk in self._cache:
            return self._cache[hunk]
        t, length, offset, crc = self._map[hunk]
        if t == _SELF:
            return self.read_hunk(offset, regen_ecc, verify)
        if t == _PARENT:
            raise ChdError("parent hunks are not supported")
        self.f.seek(offset)
        src = self.f.read(length)
        if t == _NONE:
            data = src
        else:
            codec = self.compressors[t]
            if codec == "cdlz":
                data = self._cd_decompress(src, _unlzma, regen_ecc)
            elif codec == "cdzl":
                data = self._cd_decompress(src, _inflate, regen_ecc)
            elif codec == "cdfl":
                raise UnsupportedCodec("cdfl (FLAC audio) hunks are not decoded by this tool")
            else:
                raise UnsupportedCodec(f"codec {codec!r}")
        if verify:
            if not regen_ecc:
                raise ValueError("verify needs regen_ecc=True")
            if crc16(data) != crc:
                raise ChdError(f"hunk {hunk} CRC mismatch")
        if not regen_ecc:
            if len(self._cache) > 256:
                self._cache.clear()
            self._cache[hunk] = data
        return data

    def _cd_decompress(self, src: bytes, base_codec, regen_ecc: bool) -> bytes:
        frames = self.frames_per_hunk
        complen_bytes = 2 if self.hunk_bytes < 65536 else 3
        ecc_bytes = (frames + 7) // 8
        header = ecc_bytes + complen_bytes
        base_len = int.from_bytes(src[ecc_bytes:ecc_bytes + complen_bytes], "big")
        base = base_codec(src[header:header + base_len], frames * CD_SECTOR)
        sub = _inflate(src[header + base_len:], frames * CD_SUBCODE)
        out = bytearray(self.hunk_bytes)
        for i in range(frames):
            o = i * CD_FRAME
            out[o:o + CD_SECTOR] = base[i * CD_SECTOR:(i + 1) * CD_SECTOR]
            out[o + CD_SECTOR:o + CD_FRAME] = sub[i * CD_SUBCODE:(i + 1) * CD_SUBCODE]
            if src[i // 8] & (1 << (i % 8)):
                out[o:o + 12] = SYNC
                if regen_ecc:
                    sector = bytearray(out[o:o + CD_SECTOR])
                    ecc_generate(sector)
                    out[o:o + CD_SECTOR] = sector
        return bytes(out)

    def read_frame(self, frame: int) -> bytes:
        """Return one stored frame (2352 sector bytes + 96 subcode bytes)."""
        hunk, idx = divmod(frame, self.frames_per_hunk)
        data = self.read_hunk(hunk)
        return data[idx * CD_FRAME:(idx + 1) * CD_FRAME]
