#!/usr/bin/env python3
"""Check tools/upscale_pack.py with small models made here, so it needs no download:

- "nearest", a RealESRGAN Compact network whose last layer is zero, so that it gives each
  texel four times over: the pack's images must be the textures enlarged texel for texel,
  where they can be seen;
- "context", the same with random weights, whose texels depend on their neighbours four
  texels away: a repeating texture must come out as the middle of nine copies of it does,
  so that its edges meet, and a texture done in pieces as it does in one.
Also: texels that cannot be seen take their neighbours' colour, cut-outs stay cut-outs,
textures in one colour and invisible ones are left out, images already made are kept,
--size makes smaller images, and a model file that holds code is refused without running it.
Exits with status 77 when torch, spandrel, numpy or Pillow is missing.

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""
import os
import pickle
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOL = ROOT / "tools" / "upscale_pack.py"
HEADER = "name\twidth\theight\tformat\twrap_u\twrap_v\tlists\talpha\tfilter"

try:
    import numpy as np
    import torch
    import spandrel  # noqa: F401
    from PIL import Image
    from safetensors.torch import save_file
except ImportError as e:
    print(f"test_upscale_pack: skipped: {e}")
    sys.exit(77)


def compact(scale, seed=None, feat=8, convs=2, channels=3):
    """A Compact (SRVGG) state dict: zero last layer unless seeded."""
    g = torch.Generator().manual_seed(seed or 0)
    state = {}
    shapes = [(feat, channels)] + [(feat, feat)] * convs
    for i, (out, inp) in enumerate(shapes):
        state[f"body.{2 * i}.weight"] = torch.randn(out, inp, 3, 3, generator=g) * 0.2
        state[f"body.{2 * i}.bias"] = torch.zeros(out)
        state[f"body.{2 * i + 1}.weight"] = torch.full((out,), 0.25)
    last = 2 * len(shapes)
    weight = torch.randn(channels * scale * scale, feat, 3, 3, generator=g) * 0.05
    state[f"body.{last}.weight"] = weight if seed else torch.zeros_like(weight)
    state[f"body.{last}.bias"] = torch.zeros(channels * scale * scale)
    return state


def run(*args):
    result = subprocess.run([sys.executable, "-B", str(TOOL), *map(str, args)], capture_output=True, text=True,
                            timeout=900)
    return result.returncode, result.stdout + result.stderr


def name_for(w, h, rgba):
    data = np.ascontiguousarray(rgba[..., [2, 1, 0, 3]]).tobytes()    # B, G, R, A as the digest wants
    d = 0xCBF29CE484222325
    for b in w.to_bytes(4, "little") + h.to_bytes(4, "little") + data:
        d = ((d ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f"{w}x{h}-{d:016x}.png"


def gradient(h, w):
    """Colour that runs from one side to the other, with a little noise: no edge meets its opposite."""
    y, x = np.mgrid[0:h, 0:w]
    noise = np.random.default_rng(h * w).integers(0, 16, (h, w, 4))
    image = np.stack([x * 200 // max(w - 1, 1), y * 200 // max(h - 1, 1), (x + y) * 100 // (w + h), 0 * x], axis=2)
    return (image + noise).clip(0, 255).astype(np.uint8)


def big(image, s):
    return np.repeat(np.repeat(image, s, 0), s, 1)


def main():
    failures = []

    def check(ok, what):
        if not ok:
            failures.append(what)
            print(f"FAILED: {what}", flush=True)

    rng = np.random.default_rng(7)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        save_file(compact(4), tmp / "nearest.safetensors")
        save_file(compact(4, seed=3), tmp / "context.safetensors")
        save_file(compact(4, channels=1), tmp / "grey.safetensors")
        torch.save(compact(4), tmp / "nearest.pth")

        dump = tmp / "dump"
        dump.mkdir()
        rows = []

        def add(rgba, wrap_u, wrap_v, lists, alpha):
            h, w = rgba.shape[:2]
            name = name_for(w, h, rgba)
            Image.fromarray(rgba, "RGBA").save(dump / name)
            rows.append(f"{name}\t{w}\t{h}\t1555\t{wrap_u}\t{wrap_v}\t{lists}\t{alpha}\tbilinear")
            return name

        tile = rng.integers(0, 256, (16, 16, 4), dtype=np.uint8)
        tile[..., 3] = 255
        repeat = add(tile, "repeat", "repeat", "opaque", "unseen")
        cut = rng.integers(0, 256, (16, 32, 4), dtype=np.uint8)
        cut[..., 3] = np.where(rng.random((16, 32)) < 0.4, 0, 255)
        cut[cut[..., 3] == 0, :3] = 0                    # black where it cannot be seen, as games leave it
        cutout = add(cut, "clamp", "clamp", "translucent", "seen")
        soft = gradient(12, 20)                          # its sides do not meet: clamped across
        soft[..., 3] = rng.integers(1, 256, (12, 20), dtype=np.uint8)
        smooth = add(soft, "clamp", "repeat,clamp", "translucent", "seen")
        flat = np.zeros((8, 8, 4), np.uint8)
        flat[...] = (10, 20, 30, 255)
        one_colour = add(flat, "repeat", "repeat", "opaque", "unseen")
        clear = rng.integers(0, 256, (8, 8, 4), dtype=np.uint8)
        clear[..., 3] = 0
        invisible = add(clear, "clamp", "clamp", "translucent", "seen")
        hidden = gradient(10, 10)                        # alpha never seen; top and bottom do not meet
        hidden[..., 3] = rng.integers(0, 256, (10, 10), dtype=np.uint8)
        unseen = add(hidden, "mirror", "clamp", "opaque", "unseen")
        wide = gradient(40, 300)
        wide[..., 3] = 255
        wide_name = add(wide, "clamp", "clamp", "opaque", "unseen")
        ground = rng.integers(0, 256, (16, 16, 4), dtype=np.uint8)          # clamped, but made to repeat
        ground[..., 3] = 255
        tiled = add(ground, "clamp", "clamp", "opaque", "unseen")
        (dump / "textures.tsv").write_text("# test\n" + HEADER + "\n" + "\n".join(rows) + "\n", encoding="utf-8")
        (dump / "notes.png").write_bytes(b"not a pack image")

        # The nearest model: each texture four times over where it can be seen.
        pack = tmp / "nearest"
        status, log = run(dump, pack, "--model", tmp / "nearest.safetensors", "--device", "cpu", "--tile", "64")
        check(status == 0 and "6 made, 0 there already, 2 left out" in log, f"nearest run: status {status}\n{log}")
        made = {p.name for p in pack.glob("*.png")}
        check(made == {repeat, cutout, smooth, unseen, wide_name, tiled}, f"made {sorted(made)}")
        read = lambda n: np.asarray(Image.open(pack / n).convert("RGBA"))      # noqa: E731
        check((read(repeat) == big(tile, 4)).all(), "an opaque texture is not enlarged texel for texel")
        check((read(wide_name) == big(wide, 4)).all(), "a texture done in pieces is not enlarged texel for texel")
        check((read(unseen) == big(hidden, 4)).all(), "a texture whose alpha is never seen was changed")
        out = read(cutout)
        check((out[..., 3] == big(cut[..., 3], 4)).all(), "a cut-out's alpha is not 0 and 255 where it was")
        seen = big(cut[..., 3], 4) == 255
        check((out[seen, :3] == big(cut, 4)[seen, :3]).all(), "a cut-out's visible colour changed")
        hole = (cut[..., 3] == 0)
        next_to = hole & (np.roll(cut[..., 3], 1, 1) == 255)
        check(big(next_to, 4).any() and (out[big(next_to, 4), :3].astype(int).sum(axis=1) > 0).mean() > 0.9,
              "texels next to a cut-out's edge did not take their neighbours' colour")
        out = read(smooth)
        check(np.abs(out[..., 3].astype(int) - big(soft[..., 3], 4)).max() <= 1, "smooth alpha changed")
        check((out[..., :3] == big(soft, 4)[..., :3]).all(), "colour under smooth alpha changed")
        notes = (pack / "upscaled.txt").read_text(encoding="utf-8")
        check("cut-out" in notes and "left out: one colour" in notes and "left out: nothing visible" in notes,
              f"upscaled.txt says:\n{notes}")

        # Again: nothing to do. With --replace and a .pth model: the same images.
        status, log = run(dump, pack, "--model", tmp / "nearest.safetensors", "--device", "cpu")
        check(status == 0 and "0 made, 6 there already" in log, f"second run: status {status}\n{log}")
        again = tmp / "again"
        status, log = run(dump, again, "--model", tmp / "nearest.pth", "--device", "cpu", "--only",
                          f"{repeat},{cutout[-20:-4]}")
        check(status == 0 and "2 made" in log and (read(repeat) == np.asarray(Image.open(again / repeat))).all(),
              f".pth and --only: status {status}\n{log}")

        # --size 2 from a 4x model.
        half = tmp / "half"
        status, log = run(dump, half, "--model", tmp / "nearest.safetensors", "--device", "cpu", "--size", "2",
                          "--only", repeat)
        im = Image.open(half / repeat) if (half / repeat).exists() else None
        check(status == 0 and im is not None and im.size == (32, 32), f"--size 2: status {status}\n{log}")

        # The context model: a repeating texture's edges meet, and pieces do not show.
        ctx = tmp / "context"
        status, log = run(dump, ctx, "--model", tmp / "context.safetensors", "--device", "cpu", "--tile", "64",
                          "--only", f"{repeat},{wide_name},{tiled}")
        check(status == 0 and "3 made" in log, f"context run: status {status}\n{log}")
        sys.path.insert(0, str(ROOT / "tools"))
        import upscale_pack
        up = upscale_pack.Upscaler(tmp / "context.safetensors", "cpu", "fp32", 1024)
        nine = np.tile(tile[..., :3].astype(np.float32) / 255, (3, 3, 1))
        middle = up.upscale(nine)[64:128, 64:128]
        expected = (middle * 255 + 0.5).astype(np.uint8)
        got = np.asarray(Image.open(ctx / repeat).convert("RGBA"))[..., :3]
        check(np.abs(got.astype(int) - expected).max() <= 1, "a repeating texture's edges do not meet")
        nine = np.tile(ground[..., :3].astype(np.float32) / 255, (3, 3, 1))
        expected = (up.upscale(nine)[64:128, 64:128] * 255 + 0.5).astype(np.uint8)
        got = np.asarray(Image.open(ctx / tiled).convert("RGBA"))[..., :3]
        check(np.abs(got.astype(int) - expected).max() <= 1, "a clamped texture made to repeat is not framed as one")
        whole = up.upscale(np.pad(wide[..., :3].astype(np.float32) / 255, ((32, 32), (32, 32), (0, 0)), "edge"))
        whole = (whole[128:-128, 128:-128] * 255 + 0.5).astype(np.uint8)
        got = np.asarray(Image.open(ctx / wide_name).convert("RGBA"))[..., :3]
        check(np.abs(got.astype(int) - whole).max() <= 2, "a texture done in pieces differs from one done whole")

        # Each axis framed as the list says: mirrored across and clamped down; repeating down
        # (repeat wins over clamp) and clamped across. Cut-outs stay 0 or 255.
        status, log = run(dump, ctx, "--model", tmp / "context.safetensors", "--device", "cpu",
                          "--only", f"{unseen},{smooth},{cutout}")
        check(status == 0 and "3 made" in log, f"context run 2: status {status}\n{log}")

        def framed_up(image, v, pv, u, pu):
            image = np.pad(image.astype(np.float32) / 255, ((pv, pv), (0, 0), (0, 0)), v)
            image = np.pad(image, ((0, 0), (pu, pu), (0, 0)), u)
            out = up.upscale(image)
            return out[pv * 4:out.shape[0] - pv * 4, pu * 4:out.shape[1] - pu * 4]

        got = np.asarray(Image.open(ctx / unseen).convert("RGBA"))
        want = (framed_up(hidden[..., :3], "edge", 32, "symmetric", 10) * 255 + 0.5).astype(np.uint8)
        check(np.abs(got[..., :3].astype(int) - want).max() <= 1, "a mirrored texture is not framed by its mirror image")
        got = np.asarray(Image.open(ctx / smooth).convert("RGBA"))
        want = (framed_up(soft[..., :3], "wrap", 12, "edge", 32) * 255 + 0.5).astype(np.uint8)
        check(np.abs(got[..., :3].astype(int) - want).max() <= 1, "a texture that repeats and clamps is not framed "
              "as repeating")
        a = np.repeat(soft[..., 3:], 3, axis=2)
        want = (framed_up(a, "wrap", 12, "edge", 32).mean(axis=2) * 255 + 0.5).astype(np.uint8)
        check(np.abs(got[..., 3].astype(int) - want).max() <= 1, "smooth alpha is not upscaled by the model")
        got = np.asarray(Image.open(ctx / cutout).convert("RGBA"))
        check(set(np.unique(got[..., 3])) == {0, 255}, "a cut-out's alpha is not only 0 and 255")

        # A model that fails in bf16 runs in fp32 from then on, with the same result as fp32.
        low = upscale_pack.Upscaler(tmp / "context.safetensors", "cpu", "bf16", 1024)
        real = low._infer

        def fails_low(image, autocast):
            if autocast is not None:
                raise RuntimeError("expected scalar type Float but found BFloat16")
            return real(image, autocast)

        low._infer = fails_low
        piece = tile[..., :3].astype(np.float32) / 255
        check(low.precision == "bf16" and np.array_equal(low.upscale(piece), up.upscale(piece)) and
              low.precision == "fp32" and low.autocast is None, "a model failing in bf16 did not fall back to fp32")

        # Models that cannot be used.
        status, log = run(dump, tmp / "x", "--model", tmp / "grey.safetensors", "--device", "cpu")
        check(status == 2 and "not an upscaler from RGB to RGB" in log, f"one-channel model: status {status}\n{log}")
        marker = tmp / "ran"

        class Code:
            def __reduce__(self):
                return (open, (str(marker), "w"))

        (tmp / "code.pth").write_bytes(pickle.dumps({"body.0.weight": Code()}))
        status, log = run(dump, tmp / "x", "--model", tmp / "code.pth", "--device", "cpu")
        check(status == 2 and not marker.exists(), f"a model with code in it: status {status}, ran {marker.exists()}")

    if failures:
        print(f"{len(failures)} upscale_pack checks failed")
        return 1
    print("upscale_pack test passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
