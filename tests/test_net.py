"""tools/test_net.c, which plays several machines on 127.0.0.1: builds it with the C compiler that is there, and runs it."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC = next((found for name in (os.environ.get("CC", ""), "cc", "gcc", "clang") if name and (found := shutil.which(name))), None)


class NetTest(unittest.TestCase):
    @unittest.skipUnless(CC, "needs a C compiler")
    def test_sessions(self):
        with tempfile.TemporaryDirectory() as folder:
            for name, more in (("plain", []), ("frame-clock", ["-DKR_FRAME_CLOCK"])):
                program = str(Path(folder) / f"{name}.exe")
                subprocess.run([CC, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                                *(["-D_CRT_SECURE_NO_WARNINGS"] if os.name == "nt" else []),
                                *more, str(ROOT / "tools/test_net.c"), str(ROOT / "runtime/play/kr_net.c"),
                                *(["-lws2_32"] if os.name == "nt" else []), "-o", program], check=True, timeout=180)
                for turn in range(2):                       # A busy machine may come too late once.
                    result = subprocess.run([program], capture_output=True, text=True, timeout=60)
                    if not result.returncode:
                        break
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
