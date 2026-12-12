"""Disc-free preview integrity, path and PNG tests."""

import hashlib
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import preview  # noqa: E402


def read_png(data):
    """Independently check the three chunks and undo the writer's Sub filter."""
    if not data.startswith(b"\x89PNG\r\n\x1a\n"):
        raise ValueError("missing signature")
    pos = 8
    contents = []
    for name in (b"IHDR", b"IDAT", b"IEND"):
        length, kind = struct.unpack_from(">I4s", data, pos)
        pos += 8
        chunk = data[pos:pos+length]
        crc, = struct.unpack_from(">I", data, pos+length)
        if name != kind or crc != zlib.crc32(kind + chunk):
            raise ValueError("bad chunk")
        contents.append(chunk)
        pos += length + 4
    if pos != len(data) or contents[2]:
        raise ValueError("unexpected data")
    w, h, options = struct.unpack(">II5s", contents[0])
    raw = zlib.decompress(contents[1])
    row = 1 + 3*w
    if options != bytes((8, 2, 0, 0, 0)) or len(raw) != row*h:
        raise ValueError("unexpected format or size")
    rgb = bytearray()
    for start in range(0, len(raw), row):
        if raw[start] != 1:
            raise ValueError("expected Sub filter")
        for i, x in enumerate(raw[start+1:start+row]):
            rgb.append(x if i < 3 else (x + rgb[-3]) & 255)
    return w, h, bytes(rgb)


class PreviewTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name).resolve()
        self.rgb = bytes(range(256)) * 12
        fnv = 14695981039346656037
        for x in self.rgb:
            fnv = ((fnv ^ x) * 1099511628211) % (1 << 64)
        self.data = b"P6\n32 32\n255\n" + self.rgb
        self.fields = dict.fromkeys(sorted(preview.FIELDS), 0)
        self.fields.update(width=32, height=32, segments=1, regions=1, request=7,
                           nonblack=1024, rgb_fnv64=f"{fnv:016x}")
        self.log = "katana-recomp: preview " + " ".join(f"{k}={v}" for k, v in self.fields.items())

    def test_png_and_content_digest(self):
        fields, pixels = preview.decode(self.log, self.data, 7)
        self.assertEqual(pixels, self.rgb)
        self.assertEqual(fields["rgb_sha256"], hashlib.sha256(self.rgb).hexdigest())
        path = self.tmp / "local picture.png"
        preview.save(path, fields, pixels)
        self.assertEqual(read_png(path.read_bytes()), (32, 32, pixels))
        self.assertEqual(path.read_bytes(), preview.png_bytes(fields, pixels))
        with self.assertRaises(FileExistsError):
            preview.save(path, fields, pixels)
        other = self.tmp / "other.png"
        with self.assertRaises(ValueError):
            preview.save(other, fields, pixels[::-1])
        self.assertFalse(other.exists())

    def test_batch_boundaries(self):
        second = self.log.replace("request=7", "request=9").replace("cycle=0", "cycle=1")
        log = self.log + "\n" + second
        data = self.data * 2
        self.assertEqual(preview.decode_many(log, data, [7, 9]),
                         [preview.decode(self.log, self.data, 7), preview.decode(second, self.data, 9)])
        for requests in ([], [0], [7], [9, 7], [7, 8], [7, 7], [7, 9, 10], [7, True]):
            with self.subTest(requests=requests), self.assertRaises(ValueError):
                preview.decode_many(log, data, requests)
        for payload in (data[:-1], data+b"x", self.data+b"\n"+self.data, self.data+self.data[:-1]+b"s"):
            with self.assertRaises(ValueError):
                preview.decode_many(log, payload, [7, 9])
        with self.assertRaises(ValueError):
            preview.decode_many(log.replace("cycle=0", "cycle=2"), data, [7, 9])
        with self.assertRaises(ValueError):
            preview.decode_many("\n".join(self.log.replace("request=7", f"request={i}")
                                          for i in range(1, 18)), self.data*17, range(1, 18))

    def test_demo_in_readme(self):
        file = preview.ROOT / "docs/images/afterglow.png"
        w, h, rgb = read_png(file.read_bytes())
        self.assertEqual((w, h), (800, 448))
        self.assertEqual(hashlib.sha256(rgb).hexdigest(), preview.DEMO_SHA256)

    def test_bad_metadata(self):
        for log in ("", self.log + "\n" + self.log, self.log + " width=32", self.log + " unknown=1",
                    self.log.replace("request=7", "request=8"), self.log.replace("cycle=0", "cycle=-3"),
                    self.log.replace("bad_q=0 ", ""), self.log.replace("nonblack=1024", "nonblack=0"),
                    self.log.replace("width=32", "width=1300"), self.log.replace("sorted=0", "sorted=1"),
                    self.log.replace("writes=0", "writes=1"), self.log.replace("regions=1", "regions=0"),
                    "katana-recomp: preview request=7 error=no_scene"):
            with self.subTest(log=log), self.assertRaises(ValueError):
                preview.decode(log, self.data, 7)

    def test_corrupt_stream(self):
        for data in (self.data[:-1], self.data+b"x", b"log\n"+self.data, self.data[:-1]+b"x",
                     self.data.replace(b"255\n", b"255\r\n"), self.data.replace(b"P6\n", b"P3\n")):
            with self.assertRaises(ValueError):
                preview.decode(self.log, data, 7)

    def test_reject_paths(self):
        work = self.tmp / "worktree"
        work.mkdir()
        (work / ".git").write_text("gitdir: elsewhere", encoding="ascii")
        for path in (preview.ROOT / "x.png", work / "x.png", self.tmp / "file.txt",
                     self.tmp / "x:stream.png", self.tmp / "absent/x.png"):
            with self.subTest(path=path), self.assertRaises((ValueError, OSError)):
                preview.destination(path)

    def test_report_destination(self):
        report = self.tmp / "report.html"
        self.assertEqual(preview.destination(report, ".html"), report)
        with self.assertRaises(ValueError):
            preview.destination(report)
        with self.assertRaises(ValueError):
            preview.destination(self.tmp / "report.txt", ".txt")
        with self.assertRaises(ValueError):
            preview.destination(preview.ROOT / "docs/report.html", ".html")
        report.touch()
        with self.assertRaises(FileExistsError):
            preview.destination(report, ".html")

    def test_links(self):
        repo = self.tmp / "repo"
        repo.mkdir()
        (repo / ".git").mkdir()
        link = self.tmp / "out"
        dangling = self.tmp / "image.png"
        try:
            link.symlink_to(repo, target_is_directory=True)
            dangling.symlink_to(repo / "no.png")
        except OSError:
            self.skipTest("symlink support unavailable")
        with self.assertRaises(ValueError):
            preview.destination(link / "secret.png")
        with self.assertRaises(FileExistsError):
            preview.destination(dangling)
        self.assertFalse(os.path.exists(repo / "no.png"))


if __name__ == "__main__":
    unittest.main()
