"""GDI track extents and exports using miniature synthetic sectors only."""

import contextlib
import hashlib
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

import dcdisc  # noqa: E402
import gdrom  # noqa: E402


COOKED = b"A" * 2048
USER = b"B" * 2048
RAW = bytes(15) + b"\x01" + USER + bytes(288)


class GdiTracks(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.gdi = self.root / "disc.gdi"
        self.out = self.root / "export"

    def export(self):
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            return dcdisc.main(["tracks", str(self.gdi), str(self.out)])

    def test_shared_file_mixed_data_tracks(self):
        (self.root / "all sectors.bin").write_bytes(COOKED + RAW)
        self.gdi.write_text('2\n3 45000 4 2048 "all sectors.bin" 0\n'
                            '4 45001 4 2352 "./all sectors.bin" 2048\n', encoding="ascii")
        with gdrom.open_image(str(self.gdi)) as disc:
            self.assertEqual([t.frames for t in disc.tracks], [1, 1])
            self.assertEqual(disc.read_sectors(45000, 2), COOKED + USER)
        self.assertEqual(self.export(), 0)
        self.assertEqual((self.out / "track03.iso").read_bytes(), COOKED)
        self.assertEqual((self.out / "track04.iso").read_bytes(), USER)
        self.assertEqual((self.out / "disc.toc").read_text().splitlines()[1:],
                         ["3 data 45000 1 track03.iso", "4 data 45001 1 track04.iso"])

    def test_separate_files_prefix_gap_and_audio(self):
        (self.root / "first.bin").write_bytes(b"skip" + RAW)
        (self.root / "music.raw").write_bytes(bytes(2352))
        (self.root / "last.iso").write_bytes(COOKED)
        self.gdi.write_text("3\n1 0 4 2352 first.bin 4\n2 451 0 2352 music.raw 0\n"
                            "3 45000 4 2048 last.iso 0\n", encoding="ascii")
        with gdrom.open_image(str(self.gdi)) as disc:
            self.assertEqual(disc.read_sector(0), USER)
            self.assertEqual(disc.read_sector(45000), COOKED)
            with self.assertRaises(gdrom.GdRomError):
                disc.read_sector(1)  # gap
            with self.assertRaises(gdrom.GdRomError):
                disc.read_sector(451)  # audio
        self.assertEqual(self.export(), 0)
        self.assertFalse((self.out / "track02.iso").exists())
        self.assertIn("2 audio 451 1 -", (self.out / "disc.toc").read_text())

    def audio(self, *tracks):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            try:
                status = dcdisc.main(["audio", str(self.gdi), str(self.out), *map(str, tracks)])
            except SystemExit as exc:
                status = exc.code
        return status, out.getvalue(), err.getvalue()

    def test_audio_export_is_little_endian_and_checked(self):
        # A slow ramp: as little-endian samples it is smooth, with the bytes swapped it is not.
        ramp = b"".join(struct.pack("<hh", 300 * i, -300 * i) for i in range(-50, 50)) * 6
        sound = (ramp + bytes(2352))[:2352]
        (self.root / "music.raw").write_bytes(sound + bytes(2352))
        (self.root / "data.iso").write_bytes(COOKED)
        self.gdi.write_text("2\n2 451 0 2352 music.raw 0\n3 45000 4 2048 data.iso 0\n", encoding="ascii")
        with gdrom.open_image(str(self.gdi)) as disc:
            self.assertEqual(disc.read_audio_sector(451), sound)
            with self.assertRaises(gdrom.GdRomError):
                disc.read_audio_sector(45000)                    # a data track
            disc.audio_big_endian = True                         # as a CHD stores it
            swapped = disc.read_audio_sector(451)
            self.assertEqual(swapped[0::2], sound[1::2])
            self.assertEqual(swapped[1::2], sound[0::2])
        status, listing, _ = self.audio()
        self.assertEqual(status, 0)
        self.assertEqual((self.out / "track02.raw").read_bytes(), sound + bytes(2352))
        row = listing.splitlines()[1].split()
        self.assertEqual(row[:5], ["2", "451", "2", "0.03", "15000"])
        self.assertEqual(row[5], hashlib.sha256(sound + bytes(2352)).hexdigest())
        self.assertNotEqual(self.audio()[0], 0)                  # never overwrite
        self.assertNotEqual(self.audio(3)[0], 0)                 # a data track is not audio

    def test_audio_export_refuses_swapped_samples(self):
        ramp = b"".join(struct.pack(">hh", 300 * i, -300 * i) for i in range(-50, 50)) * 6
        (self.root / "music.raw").write_bytes((ramp + bytes(2352))[:2352])
        self.gdi.write_text("1\n2 451 0 2352 music.raw 0\n", encoding="ascii")
        status, _, err = self.audio()
        self.assertNotEqual(status, 0)
        self.assertIn("reads as noise", err)

    def test_invalid_track_layout_fails_before_export(self):
        (self.root / "a").write_bytes(COOKED * 2)
        (self.root / "b").write_bytes(RAW)
        (self.root / "part").write_bytes(COOKED[:-1])
        for text in (
            "2\n1 0 4 2048 a 0",  # missing row
            "1\n1 0 0 2048 a 0",  # invalid audio width
            "1\n1 44999 4 2048 a 0",  # crosses the density boundary
            "1\n1 16777065 4 2048 a 0",  # lead-out FAD does not fit
            '1\n1 0 4 2048 a 0"',  # unmatched quote
            "2\n1 0 4 2048 a 0\n2 2 4 2048 a 0",  # same byte offset twice
            "1\n1 0 4 1024 a 0",  # unsupported size
            "1\n1 0 4 2048 part 0",  # trailing partial sector
            "1\n1 0 4 2048 a -2048",  # negative offset
            "1\n1 0 4 2048 a 4096",  # no sectors left
            "2\n1 0 4 2048 a 0\n1 2 4 2352 b 0",  # duplicate number
            "2\n1 0 4 2048 a 0\n2 1 4 2352 b 0",  # LBA overlap
            "2\n1 0 4 2048 a 0\n2 2 4 2048 a 2047",  # partial shared span
        ):
            with self.subTest(text=text):
                self.gdi.write_text(text, encoding="ascii")
                with self.assertRaises(gdrom.GdRomError):
                    gdrom.open_image(str(self.gdi))
                with self.assertRaises(SystemExit) as error:
                    self.export()
                self.assertEqual(error.exception.code, 2)
                self.assertFalse(self.out.exists())

    def test_truncated_raw_read_is_not_a_cooked_sector(self):
        track = self.root / "raw.bin"
        track.write_bytes(RAW)
        self.gdi.write_text("1\n1 0 4 2352 raw.bin 0\n", encoding="ascii")
        with gdrom.open_image(str(self.gdi)) as disc:
            track.write_bytes(RAW[:2048])
            with self.assertRaises(gdrom.GdRomError):
                disc.read_sector(0)


if __name__ == "__main__":
    unittest.main()
