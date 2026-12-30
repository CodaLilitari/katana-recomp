#!/usr/bin/env python3
"""Build a native C port or a recompiled program with a live window outside Git checkouts.

The front end needs SDL3 (zlib licence) and an OpenGL 3.3 driver. Where an SDL3
development package is installed, pkg-config finds it. Otherwise pass --sdl with
either an SDL3 development archive unpacked from
https://github.com/libsdl-org/SDL/releases (the "VC" one for Clang on Windows, the
"mingw" one for GCC) or the prefix SDL3 was installed to after building from source.

    python -B tools/play.py --standalone --overrides callbacks.csv --native game.c --scratch ../dc-work/builds

prints the path of the new kr_play executable. Run it with a disc image (docs/play.md).
For a recompiled build, pass a local boot executable in place of --standalone.

For a program to hand to players, --name gives it a name (its window, its messages, the
file it logs to), --disc-name says which disc it plays, --define sets a game's own build
switches, and --gui makes a Windows program that opens no console window. An installer
that builds on players' computers passes --allow-warnings: compilers differ in what they
warn about, and a warning should stop a developer, not a player.
"""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

from headless import CHD, CHD_FLAGS, CHD_OWN_FLAGS, ROOT, input_file, inputs, new_build, positive


def sdl_flags(args, windows):
    """Compiler flags, linker flags and an SDL3.dll to copy (or None)."""
    if args.sdl_cflags is not None or args.sdl_libs is not None:
        return shlex.split(args.sdl_cflags or ""), shlex.split(args.sdl_libs or ""), None
    if args.sdl:
        root = args.sdl.resolve()
        mingw = root / "x86_64-w64-mingw32"
        if (mingw / "include" / "SDL3" / "SDL.h").is_file():          # the "mingw" archive
            return (["-I", str(mingw / "include")],
                    ["-L", str(mingw / "lib"), "-lSDL3"], mingw / "bin" / "SDL3.dll")
        if (root / "include" / "SDL3" / "SDL.h").is_file():
            vc = root / "lib" / "x64"
            if (vc / "SDL3.lib").is_file():                              # the "VC" archive
                return ["-I", str(root / "include")], [str(vc / "SDL3.lib")], vc / "SDL3.dll"
            lib = root / "lib"                                           # an install prefix
            return ["-I", str(root / "include")], ["-L", str(lib), "-lSDL3", f"-Wl,-rpath,{lib}"], None
        raise ValueError(f"no SDL3 development files found under {root}")
    config = shutil.which(args.pkg_config)
    found = config and subprocess.run([config, "--exists", "sdl3"]).returncode == 0
    if not found:
        raise ValueError("SDL3 development files not found: pass --sdl with an SDL3 development "
                         "archive or install prefix" + ("" if windows else ", or install the SDL3 development package"))
    def ask(option):
        return shlex.split(subprocess.run([config, option, "sdl3"], check=True, capture_output=True, text=True).stdout)
    return ask("--cflags"), ask("--libs"), None


def definition(value):
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*(=[^\s]*)?", value):
        raise argparse.ArgumentTypeError(f"not NAME or NAME=VALUE: {value!r}")
    return value


def c_string(text):
    """A C string literal of `text`, as UTF-8."""
    out = []
    for byte in text.encode("utf-8"):
        out.append(f"\\{byte:03o}" if byte < 0x20 or byte >= 0x7F or byte in (0x22, 0x5C, 0x3F) else chr(byte))
    return '"' + "".join(out) + '"'


def wait_revision(paths):
    """Only the set of loop addresses matters for matching the frame clock online."""
    from recompile import read_waits
    words = "".join(f"{pc:08x}\n" for pc in sorted(read_waits(paths)))
    return hashlib.sha256(words.encode("ascii")).hexdigest()[:16]


def gui_flags(cc, work, env):
    """Keep main() with the Windows subsystem, including on Clang's MSVC target."""
    target = subprocess.run([cc, "-dumpmachine"], cwd=work, env=env, capture_output=True,
                            check=True, text=True, timeout=15).stdout.strip().lower()
    if "windows-msvc" in target:
        return ["-Xlinker", "/subsystem:windows", "-Xlinker", "/entry:mainCRTStartup"]
    return ["-mwindows"]


def build(args, work: Path, cc: Path, *, output_dir: Path) -> Path:
    windows = os.name == "nt" or "mingw" in cc.name.lower()
    cflags, libs, dll = sdl_flags(args, windows)
    gen = work / "generated"
    env = dict(os.environ, TMPDIR=str(work), TMP=str(work), TEMP=str(work))

    def run(command, timeout):
        subprocess.run(command, cwd=work, env=env, timeout=timeout, check=True)

    program_flags, program, runtime = inputs(args, work, run)

    # The same floating-point and aliasing rules as the headless build, without tracing.
    flags = ["-std=c11", args.opt, "-ffp-contract=off", "-fno-strict-aliasing",
             "-I", ROOT / "runtime/include", "-I", ROOT / "runtime/src", "-I", ROOT / "runtime/play",
             *program_flags, *cflags, *CHD_FLAGS, *(f"-D{define}" for define in args.define)]
    if args.waits:
        flags.append(f"-DKR_WAIT_REVISION=0x{wait_revision(args.waits)}ULL")
    flags.append("-D_CRT_SECURE_NO_WARNINGS" if os.name == "nt" else "-D_DEFAULT_SOURCE")
    # The program's name and the disc it plays, for its window and its messages.
    names = work / "play_names.c"
    names.write_text("/* written by tools/play.py */\n"
                     f"const char kr_play_name[] = {c_string(args.name)};\n"
                     f"const char kr_play_disc[] = {c_string(args.disc_name)};\n", encoding="utf-8")
    runtime = [p for p in runtime if p.name != "kr_headless.c"]
    sources = (program + runtime + sorted((ROOT / "runtime/lib").glob("*.c")) +
               sorted((ROOT / "runtime/play").glob("*.c")) + list(args.native) + [CHD / "unity.c", names])
    if len({src.stem for src in sources}) != len(sources):
        raise ValueError("two source files share a name; rename the --native one")

    # User-provided filenames can contain whitespace or quoting characters.
    # Keep the response file independent of the names on disk.
    objects = {src: f"unit-{i}.o" for i, src in enumerate(sources)}

    def compile_one(src):
        warnings = (["-w"] if src.parent == gen else CHD_OWN_FLAGS if src.parent == CHD
                    else ["-w"] if args.allow_warnings else ["-Wall", "-Wextra", "-Werror"])
        run([cc, *flags, *warnings, "-c", src, "-o", objects[src]], 900)

    print(f"Compiling {len(sources)} files with {cc} {args.opt} (-j {args.jobs})", flush=True)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        jobs = [pool.submit(compile_one, src) for src in sources]
        try:
            for job in as_completed(jobs):
                job.result()
        finally:
            for job in jobs:
                job.cancel()

    (work / "objects.rsp").write_text("".join(name + "\n" for name in objects.values()), encoding="utf-8")
    exe = output_dir / ("kr_play.exe" if windows else "kr_play")
    system = ["-lws2_32"] if windows else ["-lm"]                  # online play: sockets
    if windows and args.gui:
        system.extend(gui_flags(cc, work, env))
    run([cc, "@objects.rsp", *libs, *system, "-o", exe], 120)
    if dll and dll.is_file():
        shutil.copy2(dll, output_dir / dll.name)
    return exe


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("binary", nargs="?", type=input_file, help="local SH-4 boot executable for recompilation")
    parser.add_argument("--standalone", action="store_true",
                        help="build only the port's C code and native services, without a boot file or recompiler")
    parser.add_argument("--translate", action="store_true",
                        help="a player that has nothing of the game in it, and translates the boot executable from the disc as it "
                             "starts (docs/translate.md). Needs --boot-sha256 and --boot-bytes")
    parser.add_argument("--boot-sha256", metavar="HEX", help="for --translate: the executable that it is made for")
    parser.add_argument("--boot-bytes", type=positive, metavar="N", help="and its size")
    parser.add_argument("--scratch", type=Path, help="external build parent (default: system temp)")
    parser.add_argument("--cc", default=os.environ.get("CC", "clang" if os.name == "nt" else "cc"),
                        help="GCC or Clang executable name or path (default: CC, then clang or cc)")
    parser.add_argument("-j", "--jobs", type=int, choices=range(1, 9), default=min(4, os.cpu_count() or 1))
    parser.add_argument("--opt", default="-O2", choices=("-O1", "-O2", "-O3"), help="optimisation level")
    parser.add_argument("--base", type=lambda s: int(s, 0), default=0x8C010000, help="SH-4 load address")
    parser.add_argument("--per-file", type=positive, default=300, help="functions per generated C file")
    parser.add_argument("--overrides", type=input_file, action="append", default=[],
                        help="native replacement CSV for recompile.py (repeatable)")
    parser.add_argument("--waits", type=input_file, action="append", default=[],
                        help="loop addresses for recompile.py with --define KR_FRAME_CLOCK (repeatable)")
    parser.add_argument("--native", type=input_file, action="append", default=[], metavar="FILE.c",
                        help="a game's own C file of native replacements, compiled with the runtime (repeatable)")
    parser.add_argument("--sdl", type=Path,
                        help="an unpacked SDL3 development archive (VC or mingw) or an SDL3 install prefix")
    parser.add_argument("--pkg-config", default="pkg-config", help="pkg-config program (default: from PATH)")
    parser.add_argument("--sdl-cflags", help="explicit SDL3 compiler flags, replacing detection")
    parser.add_argument("--sdl-libs", help="explicit SDL3 linker flags, replacing detection")
    parser.add_argument("--name", default="katana-recomp",
                        help="the program's name: its window, its messages and its log (default: katana-recomp)")
    parser.add_argument("--disc-name", default="the disc this build was made from",
                        help="the disc it plays, as players know it, for messages about a wrong disc")
    parser.add_argument("--define", action="append", default=[], metavar="NAME[=VALUE]", type=definition,
                        help="a preprocessor definition for every file, such as a game's build switch (repeatable)")
    parser.add_argument("--gui", action="store_true",
                        help="on Windows, a program that opens no console window (its log is a file)")
    parser.add_argument("--allow-warnings", action="store_true",
                        help="do not stop at a compiler warning: for building on players' computers, whose "
                             "compilers may warn where ours do not")
    parser.add_argument("--discard-intermediates", action="store_true",
                        help="only retain the executable after compiling in a fresh temporary subdirectory")
    args = parser.parse_args(argv)
    if [args.standalone, args.translate, args.binary is not None].count(True) != 1:
        parser.error("choose either a local boot executable, --translate or --standalone")
    if args.translate and not (args.boot_bytes and re.fullmatch(r"[0-9a-fA-F]{64}", args.boot_sha256 or "")):
        parser.error("--translate needs to know the boot executable: --boot-sha256 with its 64 digits, and --boot-bytes")
    if not 0 <= args.base <= 0xFFFFFFFF:
        parser.error("--base must be a 32-bit address")
    cc = shutil.which(args.cc)
    if not cc:
        parser.error(f"compiler not found: {args.cc!r}. Set --cc to the path of GCC or Clang")
    try:
        work = new_build(args.scratch or Path(tempfile.gettempdir()))
        print(f"Build directory: {work}", flush=True)
        compiler = Path(cc).absolute()
        if args.discard_intermediates:
            with tempfile.TemporaryDirectory(prefix="compile-", dir=work) as tmp:
                directory = Path(tmp).resolve(strict=True)
                if directory.parent != work.resolve(strict=True):
                    raise ValueError("unexpected temporary build path")
                exe = build(args, directory, compiler, output_dir=work)
        else:
            exe = build(args, work, compiler, output_dir=work)
        print(f"Built: {exe}", flush=True)
        return 0
    except subprocess.TimeoutExpired as exc:
        print(f"play build: {exc}", file=sys.stderr)
        return 124
    except subprocess.CalledProcessError as exc:
        print(f"play build: {exc}", file=sys.stderr)
        return exc.returncode
    except (OSError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    sys.exit(main())
