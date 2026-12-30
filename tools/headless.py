#!/usr/bin/env python3
"""Build a fresh headless runner outside Git checkouts and optionally run it."""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
# CHD images are read through libchdr, built as one file (third_party/libchdr/README.md).
CHD = ROOT / "third_party/libchdr"
CHD_FLAGS = ["-DKR_WITH_CHD", "-I", CHD / "include"]
CHD_OWN_FLAGS = ["-w", "-I", CHD / "deps/lzma-26.02/include", "-I", CHD / "deps/miniz-3.1.2",
                 "-I", CHD / "deps/zstd-1.6.0"]


def new_build(scratch: Path) -> Path:
    """Check both the supplied path and its destination, including Git worktrees."""
    dest = scratch.resolve()
    for path in (Path(os.path.abspath(scratch)), dest):
        for parent in (path, *path.parents):
            if parent == ROOT or parent.name.casefold() == ".git" or os.path.lexists(parent / ".git"):
                raise ValueError(f"choose --scratch outside the source tree and Git checkouts ({parent})")
    dest.mkdir(parents=True, exist_ok=True)
    return Path(tempfile.mkdtemp(prefix="kr-headless-", dir=dest))


def inputs(args, work, run):
    """Return build flags, program sources and runtime units. The two paths are disjoint."""
    if getattr(args, "standalone", False):
        # headless.py also runs under python -I without the script directory on sys.path.
        if str(ROOT / "tools") not in sys.path:
            sys.path.insert(0, str(ROOT / "tools"))
        import standalone
        return standalone.prepare(args, work), [], standalone.runtime(ROOT)
    if getattr(args, "translate", False):
        if str(ROOT / "tools") not in sys.path:
            sys.path.insert(0, str(ROOT / "tools"))
        import translate
        return translate.prepare(args, work)
    gen = work / "generated"
    cmd = [sys.executable, "-I", "-B", ROOT / "tools/recompile.py", args.binary,
           "--out", gen, "--base", hex(args.base), "--per-file", str(args.per_file)]
    for table in args.overrides:
        cmd.extend(["--overrides", table])
    for table in args.waits:
        cmd.extend(["--waits", table])
    run(cmd, 90)
    return ["-I", gen], sorted(gen.glob("*.c")), sorted((ROOT / "runtime/src").glob("*.c"))


def build(args, work: Path, cc: Path, *, output_dir: Path) -> Path:
    gen = work / "generated"
    env = dict(os.environ, TMPDIR=str(work), TMP=str(work), TEMP=str(work))

    def run(command, timeout):
        subprocess.run(command, cwd=work, env=env, timeout=timeout, check=True)

    program_flags, program, runtime = inputs(args, work, run)

    flags = ["-std=c11", "-O1", "-DKR_TRACE", "-ffp-contract=off", "-fno-strict-aliasing",
             "-I", ROOT / "runtime/include", *program_flags, *CHD_FLAGS, *(f"-D{define}" for define in args.define)]
    flags.append("-D_CRT_SECURE_NO_WARNINGS" if os.name == "nt" else "-D_DEFAULT_SOURCE")
    sources = (program + runtime +
               sorted((ROOT / "runtime/lib").glob("*.c")) + list(args.native) + [CHD / "unity.c"])
    if len({src.stem for src in sources}) != len(sources):
        raise ValueError("two source files share a name; rename the --native one")

    def compile_one(src):
        warnings = (["-w"] if src.parent == gen else CHD_OWN_FLAGS if src.parent == CHD
                    else ["-Wall", "-Wextra", "-Werror"])
        run([cc, *flags, *warnings, "-c", src, "-o", src.stem + ".o"], 240)

    print(f"Compiling {len(sources)} files with {cc} (-j {args.jobs})", flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        jobs = [pool.submit(compile_one, src) for src in sources]
        try:
            for job in as_completed(jobs):
                job.result()
        finally:
            for job in jobs:
                job.cancel()

    # A small --per-file value can exceed the Windows command-line limit.
    objects = "".join(src.stem + ".o\n" for src in sources)
    (work / "objects.rsp").write_text(objects, encoding="utf-8")
    exe = output_dir / ("kr_headless.exe" if os.name == "nt" else "kr_headless")
    libs = [] if os.name == "nt" else ["-lm"]
    run([cc, "@objects.rsp", *libs, "-o", exe], 90)
    return exe


def input_file(value):
    path = Path(value).resolve()
    if not path.is_file():
        raise argparse.ArgumentTypeError(f"file not found: {path}")
    return path


def positive(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("expected a positive integer")
    return number


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("binary", nargs="?", type=input_file, help="local SH-4 boot executable for recompilation")
    parser.add_argument("--standalone", action="store_true",
                        help="build only the port's C code and native services, without a boot file or recompiler")
    parser.add_argument("--translate", action="store_true",
                        help="a runner that has nothing of the game in it, and translates the boot executable it is given as it starts "
                             "(docs/translate.md)")
    parser.add_argument("--scratch", type=Path, help="external build parent (default: system temp)")
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"),
                        help="GCC or Clang executable name or path (default: CC, then clang or cc)")
    parser.add_argument("-j", "--jobs", type=int, choices=range(1, 5), default=min(4, os.cpu_count() or 1))
    parser.add_argument("--base", type=lambda s: int(s, 0), default=0x8C010000, help="SH-4 load address")
    parser.add_argument("--per-file", type=positive, default=300, help="functions per generated C file")
    parser.add_argument("--overrides", type=input_file, action="append", default=[],
                        help="native replacement CSV for recompile.py (repeatable)")
    parser.add_argument("--waits", type=input_file, action="append", default=[], help="loops that wait, for recompile.py (repeatable)")
    parser.add_argument("--native", type=input_file, action="append", default=[], metavar="FILE.c",
                        help="a game's own C file of native replacements, compiled with the runtime (repeatable)")
    parser.add_argument("--define", action="append", default=[], metavar="NAME[=VALUE]", help="for the compiler (repeatable)")
    parser.add_argument("--build-only", action="store_true", help="leave the runner ready to use")
    parser.add_argument("--discard-intermediates", action="store_true",
                        help="only retain the runner after compiling in a fresh temporary subdirectory")
    parser.add_argument("--disc", type=Path, default=os.environ.get("KR_DISC"),
                        help="CHD or GDI image or track directory containing disc.toc (default: KR_DISC)")
    parser.add_argument("--run-timeout", type=positive, help="external deadline in seconds for the run")
    args = parser.parse_args(argv)
    if args.standalone and (args.binary or args.translate):
        parser.error("choose either a local boot executable or --standalone")
    if not args.standalone and not args.binary and not (args.translate and args.build_only):
        parser.error("name a local boot executable. Only --standalone and a build of --translate that is not run need none")
    if not 0 <= args.base <= 0xFFFFFFFF:
        parser.error("--base must be a 32-bit address")
    cc = shutil.which(args.cc)
    if not cc:
        parser.error(f"compiler not found: {args.cc!r}. Set --cc to the path of GCC or Clang")
    env = os.environ.copy()
    if not args.build_only:
        if env.get("KR_PREVIEW_RGB", "").lstrip("0") == "1":
            parser.error("use --build-only and tools/preview.py capture for binary preview output")
        if args.disc:
            tracks = args.disc.resolve()
            if not ((tracks / "disc.toc").is_file() or
                    (tracks.is_file() and tracks.suffix.lower() in (".chd", ".gdi"))):
                parser.error(f"{tracks}: expected a CHD, GDI or track directory containing disc.toc")
            env["KR_DISC"] = str(tracks)
        elif args.standalone:
            parser.error("--standalone needs --disc or KR_DISC at run time, or use --build-only")
        if args.run_timeout is None:
            try:
                seconds = int(env.get("KR_TIMEOUT", "20"))
            except ValueError:
                parser.error("KR_TIMEOUT must be a number of seconds")
            args.run_timeout = max(30, seconds + 10)

    try:
        work = new_build(args.scratch or Path(tempfile.gettempdir()))
        print(f"Build directory: {work}", flush=True)
        compiler = Path(cc).absolute()
        if args.discard_intermediates:
            # Only this invocation's temporary directory is disposable.
            # Link directly into its fresh parent so the runner survives.
            with tempfile.TemporaryDirectory(prefix="compile-", dir=work) as tmp:
                directory = Path(tmp).resolve(strict=True)
                if directory.parent != work.resolve(strict=True):
                    raise ValueError("unexpected temporary build path")
                exe = build(args, directory, compiler, output_dir=work)
        else:
            exe = build(args, work, compiler, output_dir=work)
        print(f"Built: {exe}", flush=True)
        if args.build_only:
            return 0
        command = [exe] if args.standalone else [exe, args.binary, hex(args.base)]
        child = subprocess.run(command, cwd=work,
                               env=env, timeout=args.run_timeout)
        return child.returncode
    except subprocess.TimeoutExpired as exc:
        print(f"headless: {exc}", file=sys.stderr)
        return 124
    except subprocess.CalledProcessError as exc:
        print(f"headless build: {exc}", file=sys.stderr)
        return exc.returncode
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    code = main()
    sys.exit(128 - code if code < 0 else code)
