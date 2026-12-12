"""Synthetic CHD v5 cdfl and data-track tests. No disc image required."""

import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import chd  # noqa: E402
import dcdisc  # noqa: E402
import gdrom  # noqa: E402


def flac_crc(data, width, poly):
    """FLAC CRCs, initial value zero. See RFC 9639, section 9."""
    crc = 0
    for byte in data:
        crc ^= byte << (width - 8)
        for _ in range(8):
            crc = (crc << 1) ^ (poly if crc & (1 << (width - 1)) else 0)
    return (crc & ((1 << width) - 1)).to_bytes(width // 8, "big")


def frame(index, left, right, rate=9):
    # Fixed block, 588 samples, 44100 Hz, two independent 16-bit constant subframes.
    hdr = struct.pack(">BBBBBH", 0xFF, 0xF8, 0x70 | rate, 0x18, index, 587)
    data = hdr + flac_crc(hdr, 8, 0x07) + struct.pack(">BhBh", 0, left, 0, right)
    return data + flac_crc(data, 16, 0x8005)


def deflate(data):
    d = zlib.compressobj(wbits=-15)
    return d.compress(data) + d.flush()


PAIRS = [(0x1234, -0x4567), (-32768, 32767)]
STREAM = b"".join(frame(i, *pair) for i, pair in enumerate(PAIRS))
SECTORS = [struct.pack(">hh", *pair) * 588 for pair in PAIRS]
USER_DATA = b"".join(s[16:2064] for s in SECTORS)
SUBCODE = bytes(range(192))
PAYLOAD = STREAM + deflate(SUBCODE)
RAW = SECTORS[0] + SUBCODE[:96] + SECTORS[1] + SUBCODE[96:]


def image(payload=PAYLOAD, crc=chd.crc16(RAW), codec="cdfl"):
    """In-memory CHD with one compressed hunk and one self-reference."""
    c = chd.ChdFile.__new__(chd.ChdFile)
    c.f = io.BytesIO(payload)
    c.hunk_bytes = len(RAW)
    c.frames_per_hunk = 2
    c._map = [(0, len(payload), 0, crc), (5, 0, 0, 0)]
    c.compressors = [codec]
    c._cache = {}
    disc = gdrom.ChdImage.__new__(gdrom.ChdImage)
    disc.chd = c
    disc.tracks = [gdrom.TrackSpan(1, 0, 2, False), gdrom.TrackSpan(2, 2, 2, True, 2)]
    return disc


class ChdTracks(unittest.TestCase):
    """One cdzl hunk with three tracks, each padded to four stored frames."""

    cooked = b"C" * 16 + bytes(2016) + b"D" * 16
    raw = bytes(16) + b"R" * 2048 + bytes(288)

    def setUp(self):
        frames = [bytes(2352)] * 12
        frames[0] = self.cooked + bytes(304)
        frames[4] = b"A" * 2352
        frames[8] = self.raw
        unpacked = b"".join(frame + bytes(96) for frame in frames)
        base = deflate(b"".join(frames))
        payload = struct.pack(">HH", 0, len(base)) + base + deflate(bytes(12 * 96))
        crc = chd.crc16(unpacked)
        # Flat Huffman tree (test_chd_unit), codec 0, length and CRC, four pad bits.
        bits = b"\x41\x4c" + ((len(payload) << 20) | (crc << 4)).to_bytes(5, "big")
        entry = struct.pack(">IQ", len(payload), (124 << 16) | crc)
        table = struct.pack(">IQBBBB", len(bits), (124 << 16) | chd.crc16(entry), 16, 0, 0, 0) + bits
        self.meta = 124 + len(payload) + len(table)
        header = struct.pack(">8sII16sQQQII", b"MComprHD", 124, 5, b"cdzl", len(unpacked),
                             124 + len(payload), self.meta, len(unpacked), 2448)
        blob = header + bytes(60) + payload + table
        for number, kind in enumerate(("MODE1", "AUDIO", "MODE1_RAW"), 1):
            record = f"TRACK:{number} TYPE:{kind} FRAMES:1 PAD:0\0".encode("ascii")
            nxt = len(blob) + 16 + len(record) if number < 3 else 0
            blob += struct.pack(">4sIQ", b"CHGD", len(record), nxt) + record
        self.blob = blob

    def test_mixed_mode1_and_padding(self):
        with patch("chd.open", return_value=io.BytesIO(self.blob)), gdrom.ChdImage("mixed.chd") as disc:
            self.assertEqual([(t.lba, t.chd_first_frame) for t in disc.tracks], [(0, 0), (1, 4), (2, 8)])
            self.assertEqual(disc.read_raw_sector(0), self.cooked)
            self.assertEqual(disc.read_sector(0), self.cooked)
            self.assertEqual(disc.read_raw_sector(1), b"A" * 2352)
            with self.assertRaises(gdrom.GdRomError):
                disc.read_sector(1)
            self.assertEqual(disc.read_raw_sector(2), self.raw)
            self.assertEqual(disc.read_sector(2), self.raw[16:2064])

    def test_mixed_export(self):
        with (tempfile.TemporaryDirectory() as tmp, patch("chd.open", return_value=io.BytesIO(self.blob)),
              contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO())):
            self.assertEqual(dcdisc.main(["tracks", "mixed.chd", tmp, "--require-cdfl"]), 0)
            self.assertEqual((Path(tmp) / "track01.iso").read_bytes(), self.cooked)
            self.assertFalse((Path(tmp) / "track02.iso").exists())
            self.assertEqual((Path(tmp) / "track03.iso").read_bytes(), self.raw[16:2064])

    def test_bad_track_metadata(self):
        cases = {
            "short file header": self.blob[:56],
            "partial hunk": self.blob[:56] + struct.pack(">I", 2447) + self.blob[60:],
            "cycle": self.blob[:self.meta + 8] + struct.pack(">Q", self.meta) + self.blob[self.meta + 16:],
            "short record header": self.blob[:self.meta + 12],
            "short payload": self.blob[:-1],
            "duplicate number": self.blob.replace(b"TRACK:2", b"TRACK:1"),
            "malformed number": self.blob.replace(b"TRACK:2", b"TRACK:x"),
            "missing type": self.blob.replace(b"TYPE:", b"NAME:", 1),
            "duplicate field": self.blob.replace(b"TYPE:AUDIO", b"TRACK:2   "),
            "empty track": self.blob.replace(b"FRAMES:1", b"FRAMES:0"),
            "oversized track": self.blob.replace(b"FRAMES:1", b"FRAMES:9"),
            "oversized padding": self.blob.replace(b"PAD:0", b"PAD:2", 1),
            "mixed metadata": self.blob.replace(b"CHGD", b"CHT2", 1),
            "unsupported type": self.blob.replace(b"MODE1", b"MODE2", 1),
        }
        for case, bad in cases.items():
            stream = io.BytesIO(bad)
            with self.subTest(case=case), patch("chd.open", return_value=stream):
                with self.assertRaises((chd.ChdError, gdrom.GdRomError)):
                    gdrom.ChdImage("bad.chd")
                self.assertTrue(stream.closed)


class CdflReader(unittest.TestCase):
    def test_real_decoder(self):
        try:
            chd.require_cdfl()
        except chd.MissingFlac as exc:
            self.skipTest(str(exc))
        with image() as disc:
            self.assertEqual(disc.chd.read_hunk(1, verify=True), RAW)
            self.assertEqual(disc.chd.read_hunk(0, regen_ecc=True, verify=True), RAW)
            self.assertEqual(disc.read_sectors(0, 2), USER_DATA)
            with self.assertRaises(gdrom.GdRomError):
                disc.read_sector(2)

        # Valid stereo FLAC, but at 48 kHz. Reject before returning any sector.
        wrong_rate = b"".join(frame(i, *pair, rate=10) for i, pair in enumerate(PAIRS))
        with image(wrong_rate + deflate(SUBCODE)) as disc, self.assertRaisesRegex(chd.ChdError, "FLAC frame"):
            disc.chd.read_hunk(0)

        bad = bytearray(PAYLOAD)
        bad[len(STREAM) - 1] ^= 1  # FLAC frame CRC
        with image(bad) as disc, self.assertRaisesRegex(chd.ChdError, "FLAC frame"):
            disc.chd.read_hunk(0)

    @patch("chd._libflac")
    def test_bad_hunk_crc_never_cached(self, library):
        library.return_value.decode.return_value = (b"".join(SECTORS), len(STREAM))
        with image(crc=chd.crc16(RAW) ^ 1) as disc:
            with self.assertRaisesRegex(chd.ChdError, "hunk 0 CRC mismatch"):
                disc.read_sector(0)  # implicit verification
            self.assertFalse(disc.chd._cache)

    @patch("chd._libflac")
    def test_bad_subcode(self, library):
        library.return_value.decode.return_value = (b"".join(SECTORS), len(STREAM))
        for payload in (PAYLOAD[:-1], PAYLOAD + b"x", STREAM + deflate(SUBCODE + b"x")):
            with self.subTest(length=len(payload)), image(payload) as disc:
                with self.assertRaisesRegex(chd.ChdError, "deflate"):
                    disc.chd.read_hunk(0)

    @patch.dict(os.environ, KR_LIBFLAC="local.dll")
    def test_disallow_relative_library_path(self):
        with patch("ctypes.CDLL") as loader, self.assertRaisesRegex(chd.ChdError, "absolute path"):
            chd._libflac.__wrapped__()  # bypass process-wide cache
        loader.assert_not_called()

    def test_incompatible_library(self):
        with (patch.dict(os.environ, KR_LIBFLAC=str(Path.cwd() / "fixture.dll")),
              patch("ctypes.CDLL", return_value=object()),
              self.assertRaisesRegex(chd.ChdError, "cannot load libFLAC")):
            chd._libflac.__wrapped__()

    @unittest.skipUnless(os.name == "nt", "Windows DLL search")
    @patch.dict(os.environ, KR_LIBFLAC="")
    def test_windows_requires_explicit_dll(self):
        with patch("ctypes.util.find_library") as find, patch("ctypes.CDLL") as loader:
            self.assertIsNone(chd._libflac.__wrapped__())
            find.assert_not_called()
            loader.assert_not_called()


class DiscOutput(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name) / "output tracks"
        self.log = io.StringIO()

    def run_tool(self, command, disc, *args):
        with (patch("dcdisc.open_image", return_value=disc),
              contextlib.redirect_stdout(self.log), contextlib.redirect_stderr(self.log)):
            return dcdisc.main([command, "fixture.chd", str(self.out), *args])

    def export(self, disc, *args):
        return self.run_tool("tracks", disc, *args)

    def extract(self, *paths):
        disc = image()
        disc.walk = lambda: [gdrom.DirEntry(p, 0, 4, False) for p in paths]
        disc.read_file = lambda entry: b"test"
        return self.run_tool("extract", disc)

    def test_extract_failure_leaves_no_empty_file(self):
        for request in (("/ok", "/missing"), ("/ok",)):
            disc = image()
            disc.walk = lambda: [gdrom.DirEntry("/ok", 0, 4, False)]
            with (patch.object(disc, "read_file", side_effect=chd.ChdError("read failed")) as read,
                  self.assertRaises(SystemExit)):
                self.run_tool("extract", disc, *request)
            self.assertEqual(read.call_count, int(len(request) == 1))
            self.assertFalse(self.out.exists())

    def test_track_collisions_before_any_write(self):
        for target in ("track01.iso", "track03.iso", "disc.toc"):
            with self.subTest(target=target):
                self.out = self.out.parent / target.replace(".", "_")
                self.out.mkdir()
                (self.out / target).write_bytes(b"original")
                disc = image()
                disc.tracks.append(gdrom.TrackSpan(3, 4, 2, False))
                with self.assertRaises(SystemExit):
                    self.export(disc)
                self.assertEqual(list(self.out.iterdir()), [self.out / target])
                self.assertEqual((self.out / target).read_bytes(), b"original")

    def test_extract_collision_before_any_write(self):
        self.out.mkdir()
        (self.out / "keep").write_bytes(b"original")
        with self.assertRaises(SystemExit):
            self.extract("/subdir/first", "/keep")
        self.assertFalse((self.out / "subdir").exists())
        self.assertEqual((self.out / "keep").read_bytes(), b"original")
        self.assertEqual(self.extract("/subdir/first"), 0)
        self.assertEqual((self.out / "subdir/first").read_bytes(), b"test")
        self.assertEqual((self.out / "keep").read_bytes(), b"original")

    def test_exclusive_create_after_preflight(self):
        self.out.mkdir()
        for target in ("track01.iso", "disc.toc", "example"):
            with self.subTest(target=target):
                dst = self.out / target
                with (patch("dcdisc.os.makedirs", side_effect=lambda *a, **kw: dst.write_bytes(b"other")),
                      self.assertRaises(SystemExit)):
                    if target == "example":
                        self.extract("/example")
                    else:
                        self.export(image(), "2" if target == "disc.toc" else "1")
                self.assertEqual(dst.read_bytes(), b"other")

    def test_reject_malformed_or_duplicate_paths(self):
        for name in ("/../escape", "/a/../../escape", "/..\\escape", "//server/share", "/C:/escape",
                     "/name:stream", "/a/./b", "/a//b", "/first", "/first/nested"):
            with (self.subTest(path=name), patch("dcdisc.os.makedirs", side_effect=AssertionError),
                  patch("dcdisc.open", create=True, side_effect=AssertionError), self.assertRaises(SystemExit)):
                self.extract("/first", name)
            self.assertFalse(self.out.exists())
        self.assertFalse((self.out.parent / "escape").exists())

    def test_extract_cannot_follow_directory_link(self):
        self.out.mkdir()
        elsewhere = self.out.parent / "elsewhere"
        elsewhere.mkdir()
        try:
            (self.out / "link").symlink_to(elsewhere, target_is_directory=True)
        except OSError as exc:
            self.skipTest(str(exc))
        with self.assertRaises(SystemExit):
            self.extract("/link/file")
        self.assertFalse((elsewhere / "file").exists())

    @patch("chd._libflac")
    def test_data_only_export(self, library):
        library.return_value.decode.return_value = (b"".join(SECTORS), len(STREAM))
        self.out.mkdir()
        (self.out / "keep").write_bytes(b"original")
        self.assertEqual(self.export(image(), "1", "2", "--require-cdfl"), 0)
        self.assertEqual((self.out / "keep").read_bytes(), b"original")
        self.assertEqual((self.out / "track01.iso").read_bytes(), USER_DATA)
        self.assertFalse((self.out / "track02.iso").exists())
        toc = (self.out / "disc.toc").read_text()
        self.assertIn("2 audio 2 2 -", toc)
        self.assertNotIn("zeros", toc)

    @patch("chd._libflac", return_value=None)
    def test_missing_library(self, library):
        with image() as disc, self.assertRaises(chd.MissingFlac):
            disc.read_sector(0)
        with self.assertRaises(SystemExit) as error:
            self.export(image(), "--require-cdfl")
        self.assertEqual(error.exception.code, 2)
        self.assertFalse(self.out.exists())
        self.assertIn("KR_LIBFLAC", self.log.getvalue())
        self.assertEqual(self.export(image()), 0)
        self.assertIn("warning:", self.log.getvalue())
        self.assertEqual((self.out / "track01.iso").read_bytes(), bytes(4096))
        self.assertIn("2 sectors in FLAC-coded hunks written as zeros", (self.out / "disc.toc").read_text())

    @patch("chd._libflac")
    def test_cdzl_requires_no_library(self, library):
        base = deflate(b"".join(SECTORS))
        payload = struct.pack(">BH", 0, len(base)) + base + deflate(SUBCODE)
        self.assertEqual(self.export(image(payload, codec="cdzl"), "--require-cdfl"), 0)
        self.assertEqual((self.out / "track01.iso").read_bytes(), USER_DATA)
        library.assert_not_called()

    @patch("chd._libflac")
    def test_fallback_never_masks_corruption_or_other_codecs(self, library):
        library.return_value.decode.return_value = (b"".join(SECTORS), len(STREAM))
        for disc in (image(crc=chd.crc16(RAW) ^ 1), image(codec="xxxx")):
            self.out = self.out.parent / disc.chd.compressors[0]
            with self.subTest(codec=disc.chd.compressors[0]), self.assertRaises(SystemExit) as error:
                self.export(disc)
            self.assertEqual(error.exception.code, 2)
            self.assertFalse((self.out / "disc.toc").exists())
            self.assertNotIn("Substituting", self.log.getvalue())


if __name__ == "__main__":
    unittest.main()
