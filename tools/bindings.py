#!/usr/bin/env python3
"""Check bindings files for the play build without building a play program.

    python -B tools/bindings.py FILE [FILE...]

Reads the files in order over the built-in bindings, as `kr_play --bindings` does, and
prints the table that results in the same form (docs/input.md). A file with anything
wrong in it is reported with its line number, and the exit status is 1.

Needs only a C compiler: it builds runtime/play/kr_input.c on its own, in a temporary
folder.
"""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def check(files, cc):
    """Returns (status, stdout, stderr) of reading the files over the built-in bindings."""
    with tempfile.TemporaryDirectory(prefix="kr-bindings-") as tmp:
        exe = Path(tmp) / ("kr_bindings.exe" if os.name == "nt" else "kr_bindings")
        flags = ["-std=c11", "-O1", "-DKR_INPUT_MAIN", "-I", ROOT / "runtime/play"]
        if os.name == "nt":
            flags.append("-D_CRT_SECURE_NO_WARNINGS")
        subprocess.run([cc, *flags, ROOT / "runtime/play/kr_input.c", *([] if os.name == "nt" else ["-lm"]), "-o", exe],
                       check=True, cwd=tmp, timeout=120)
        result = subprocess.run([exe, *[Path(f).resolve() for f in files]], cwd=tmp, capture_output=True, text=True, timeout=30)
    return result.returncode, result.stdout, result.stderr


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("files", nargs="*", type=Path, help="bindings files, read in this order")
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"))
    args = parser.parse_args(argv)
    cc = shutil.which(args.cc)
    if not cc:
        parser.error(f"compiler not found: {args.cc!r}")
    for path in args.files:
        if not path.is_file():
            parser.error(f"not a file: {path}")
    status, out, err = check(args.files, cc)
    sys.stdout.write(out)
    sys.stderr.write(err)
    return 1 if status else 0


if __name__ == "__main__":
    sys.exit(main())
