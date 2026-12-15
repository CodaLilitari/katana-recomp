#!/usr/bin/env python3
"""Make a texture pack from a dump by upscaling every texture with an image model.

    python upscale_pack.py DUMP PACK --model MODEL [options]

DUMP is a folder that `kr_play --dump-textures` wrote: PNG images named for a pack, and
its list, textures.tsv, of how the game draws each one. PACK gets an image for each, the
model's scale times the size, under the same name (docs/play.md#texture-packs). An image
already in PACK is left alone, so the pack grows with each new dump, and a run that stops
can be started again.

MODEL is any single-image upscaler spandrel can load (ESRGAN, Compact, SwinIR, DAT, RGT,
SPAN, PLKSR and many more), a .safetensors file or a .pth file. A .pth is read as weights
only, never as code. torch, spandrel, numpy and Pillow must be installed: a ComfyUI install
has them all, and its Python can run this.

What the list says changes how each texture is made:
- One that repeats is upscaled inside a ring of its own opposite edges, so that its edges
  still meet when it repeats; one that is mirrored, inside its mirror image; one that is
  clamped, inside copies of its edge texels, unless its opposite edges meet as a repeating
  texture's do (ground drawn a tile to a polygon, say): then it is framed as one.
- Where the game never sees a texture's alpha, the colour is upscaled as it is and the alpha
  carried across texel for texel.
- Where it does, texels it cannot see (alpha 0) first take the colour of their visible
  neighbours, so that edges do not darken; the alpha is upscaled by the model too, and if it
  was only ever 0 or 255 (a cut-out) it stays only 0 or 255.
Without a list every texture is taken to be clamped, its alpha seen if it has any.
Textures in one colour, and ones with nothing visible, are left out: an image for them
would look the same.

Options:
    --device auto|cuda|cpu       where the model runs (auto: a GPU if torch has one)
    --precision auto|fp32|fp16|bf16
                                 auto: bf16 or fp16 on a GPU where the model allows, else fp32;
                                 a texture that comes out wrong in either is done again in fp32
    --tile N                     largest piece the model gets at once, in texels, 64 or more
                                 (default 256 on a GPU, 128 otherwise); larger textures go in
                                 overlapping pieces
    --border N                   most texels of context around a texture (default 32)
    --size N                     the pack's images at N times the texture's size (default: the
                                 model's scale; smaller is made from the model's image)
    --only NAME[,NAME...]        just these textures (names or their digests)
    --limit N                    at most N textures
    --replace                    remake images already in PACK

SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
"""
import argparse
import os
import sys
import time
from pathlib import Path

LIST = "textures.tsv"
HEADER = "name\twidth\theight\tformat\twrap_u\twrap_v\tlists\talpha\tfilter"
PAD_MODES = {"repeat": "wrap", "mirror": "symmetric", "clamp": "edge"}


def pack_name(name):
    """The digest a pack image's name gives (kr_texpack_name_digest), or None."""
    if len(name) < 20 or name[-4:].lower() != ".png":
        return None
    digits = name[-20:-4]
    hexdigits = "0123456789abcdefABCDEF"
    if any(c not in hexdigits for c in digits) or (len(name) > 20 and name[-21] in hexdigits):
        return None
    return int(digits, 16)


def read_list(folder):
    """How the game draws each texture, by file name, from the dump's textures.tsv."""
    uses = {}
    path = folder / LIST
    if not path.is_file():
        return uses
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        fields = line.split("\t")
        if line.startswith("#") or line == HEADER or len(fields) != 9:
            continue
        words = [set(f.split(",")) - {"-"} for f in fields[4:7]] + [set(fields[8].split(",")) - {"-"}]
        uses[fields[0]] = {"format": fields[3], "wrap_u": words[0], "wrap_v": words[1], "lists": words[2],
                           "alpha": fields[7] == "seen", "filter": words[3]}
    return uses


def pad_mode(wraps):
    """Repeating wins (a seam there shows most), then mirroring, then clamping."""
    for wrap in ("repeat", "mirror", "clamp"):
        if wrap in wraps:
            return PAD_MODES[wrap]
    return "edge"


def edges_meet(np, rgba, axis):
    """Do a texture's opposite edges (columns for axis 1, rows for axis 0) differ no more than
    neighbouring lines inside it do? Then it was drawn to repeat, whatever its use."""
    image = rgba.astype(np.int16)
    if image.shape[axis] < 4:
        return False
    first, last = np.take(image, 0, axis), np.take(image, -1, axis)
    seam = np.abs(first - last).mean()
    inside = np.abs(np.diff(image, axis=axis)).mean()
    return bool(seam <= 1.5 * inside + 2)


class Upscaler:
    def __init__(self, path, device, precision, tile):
        import numpy
        import torch
        import spandrel
        self.np, self.torch = numpy, torch
        if path.suffix.lower() == ".safetensors":
            from safetensors.torch import load_file
            state = load_file(str(path), device="cpu")
        elif path.suffix.lower() in (".pth", ".pt", ".bin"):
            state = torch.load(str(path), map_location="cpu", weights_only=True)   # weights, never code
        else:
            raise ValueError(f"{path}: not a .safetensors or .pth model")
        canonical = getattr(spandrel, "canonicalize_state_dict", None)
        if canonical:
            state = canonical(state)
        if device == "auto":
            device = "cuda" if torch.cuda.is_available() else "cpu"
        self.device = torch.device(device)
        model = spandrel.ModelLoader(device="cpu").load_from_state_dict(state)
        if not isinstance(model, spandrel.ImageModelDescriptor) or model.input_channels != 3 \
                or model.output_channels != 3:
            raise ValueError(f"{path}: not an upscaler from RGB to RGB")
        self.model = model.to(self.device).eval()        # weights in fp32
        self.scale = model.scale
        self.name = f"{path.name} ({model.architecture.name}, {model.scale}x)"
        if precision == "auto":
            precision = "fp32"
            if self.device.type == "cuda":
                if model.supports_bfloat16 and torch.cuda.is_bf16_supported():
                    precision = "bf16"
                elif model.supports_half:
                    precision = "fp16"
        if (precision == "fp16" and not model.supports_half) or (precision == "bf16" and not model.supports_bfloat16):
            raise ValueError(f"{path}: the model cannot run in {precision}")
        # Weights stay in fp32; bf16 and fp16 are autocast, which keeps what a model computes
        # in fp32 in fp32. A model that still fails in them, or gives what is not a number,
        # runs in fp32 from then on.
        self.precision = precision
        self.autocast = {"fp16": torch.float16, "bf16": torch.bfloat16}.get(precision)
        self.tile = tile or (256 if self.device.type == "cuda" else 128)

    def _infer(self, image, autocast):
        """image: H x W x 3 float32 in 0..1 -> (H*s) x (W*s) x 3 float32, or None if not finite."""
        torch = self.torch
        x = torch.from_numpy(self.np.ascontiguousarray(image.transpose(2, 0, 1)))[None].to(self.device)
        with torch.inference_mode(), torch.autocast(self.device.type, dtype=autocast or torch.float32,
                                                    enabled=autocast is not None):
            y = self.model(x)
        y = y.float()[0].permute(1, 2, 0).cpu().numpy()
        if not self.np.isfinite(y).all():
            return None
        return self.np.clip(y, 0.0, 1.0)

    def _piece(self, image):
        if self.autocast is not None:
            try:
                y = self._infer(image, self.autocast)
                if y is not None:
                    return y
                why = "what it gave was not a number"
            except RuntimeError as e:
                why = str(e).splitlines()[0]
            print(f"upscale_pack: the model fails in {self.precision} ({why}); it runs in fp32 from now on",
                  file=sys.stderr, flush=True)
            self.autocast = None
            self.precision = "fp32"
        y = self._infer(image, None)
        if y is None:
            raise FloatingPointError("the model's output is not finite")
        return y

    def upscale(self, image):
        """Any size: in overlapping pieces of at most tile x tile. Where pieces overlap, a
        piece's outermost texels count for nothing (they lacked the texels beyond its edge)
        and the next ones fade in."""
        np = self.np
        h, w = image.shape[:2]
        tile, s = self.tile, self.scale
        if h <= tile and w <= tile:
            return self._piece(image)
        overlap = max(16, tile // 8)
        margin = overlap // 2

        def starts(n):
            if n <= tile:
                return [0]
            step = tile - 2 * overlap
            return list(range(0, n - tile, step)) + [n - tile]

        def ramp(length, before, after):
            r = np.ones(length, np.float32)
            dead, fade = margin * s, (overlap - margin) * s
            rise = (np.arange(fade, dtype=np.float32) + 0.5) / fade
            if before:
                r[:dead] = 0
                r[dead:dead + fade] = rise
            if after:
                r[length - dead:] = 0
                r[length - dead - fade:length - dead] = np.minimum(r[length - dead - fade:length - dead], rise[::-1])
            return r

        out = np.zeros((h * s, w * s, 3), np.float32)
        weight = np.zeros((h * s, w * s, 1), np.float32)
        for y0 in starts(h):
            for x0 in starts(w):
                th, tw = min(tile, h - y0), min(tile, w - x0)
                piece = self._piece(image[y0:y0 + th, x0:x0 + tw])
                ramp_y = ramp(th * s, y0 > 0, y0 + th < h)
                ramp_x = ramp(tw * s, x0 > 0, x0 + tw < w)
                wgt = (ramp_y[:, None] * ramp_x[None, :])[..., None]
                out[y0 * s:(y0 + th) * s, x0 * s:(x0 + tw) * s] += piece * wgt
                weight[y0 * s:(y0 + th) * s, x0 * s:(x0 + tw) * s] += wgt
        return out / np.maximum(weight, 1e-6)


def bleed(np, rgb, visible):
    """Give texels that cannot be seen the mean colour of their seen neighbours, spreading out
    until every texel has one."""
    rgb = rgb.copy()
    known = visible.copy()
    steps = 0
    while not known.all() and steps < max(rgb.shape[:2]):
        total = np.zeros_like(rgb)
        count = np.zeros(known.shape, np.float32)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1), (-1, -1), (-1, 1), (1, -1), (1, 1)):
            k = np.roll(known, (dy, dx), (0, 1))
            total += np.roll(rgb, (dy, dx), (0, 1)) * k[..., None]
            count += k
        new = ~known & (count > 0)
        rgb[new] = total[new] / count[new][:, None]
        known |= new
        steps += 1
    return rgb


def make(up, np, Image, rgba, use, border, size):
    """The pack's image for one texture (H x W x 4 uint8), and a few words on how it was made;
    None if it needs none."""
    h, w = rgba.shape[:2]
    if (rgba == rgba[0, 0]).all():
        return None, "one colour"
    alpha = rgba[..., 3]
    seen = use["alpha"] if use else bool((alpha < 255).any())
    if seen and not alpha.any():
        return None, "nothing visible"
    modes = [pad_mode(use["wrap_v"]) if use else "edge", pad_mode(use["wrap_u"]) if use else "edge"]
    for axis in (0, 1):
        if modes[axis] == "edge" and edges_meet(np, rgba, axis):
            modes[axis] = "wrap"
    pads = [min(border, n) if mode != "edge" else border for mode, n in zip(modes, (h, w))]

    def framed(image):
        image = np.pad(image, ((pads[0], pads[0]), (0, 0), (0, 0)), mode=modes[0])
        return np.pad(image, ((0, 0), (pads[1], pads[1]), (0, 0)), mode=modes[1])

    def unframed(image):
        s = up.scale
        return image[pads[0] * s:image.shape[0] - pads[0] * s, pads[1] * s:image.shape[1] - pads[1] * s]

    rgb = rgba[..., :3].astype(np.float32) / 255
    partly = seen and (alpha < 255).any()
    if partly:
        rgb = bleed(np, rgb, alpha > 0)
    out_rgb = unframed(up.upscale(framed(rgb)))
    cut_out = partly and bool(np.isin(alpha, (0, 255)).all())
    if partly:
        a = np.repeat((alpha.astype(np.float32) / 255)[..., None], 3, axis=2)
        out_a = unframed(up.upscale(framed(a))).mean(axis=2)
        if cut_out:
            out_a = (out_a >= 0.5).astype(np.float32)
        how = "cut-out" if cut_out else "alpha"
    else:
        out_a = np.repeat(np.repeat(alpha.astype(np.float32) / 255, up.scale, 0), up.scale, 1)
        how = "opaque" if not seen else "alpha all 255"
    image = np.concatenate([out_rgb, out_a[..., None]], axis=2)
    image = (image * 255 + 0.5).astype(np.uint8)
    if size != up.scale:
        target = (w * size, h * size)
        colour = Image.fromarray(np.ascontiguousarray(image[..., :3]), "RGB").resize(target, Image.LANCZOS)
        a = Image.fromarray(np.ascontiguousarray(image[..., 3]), "L").resize(
            target, Image.NEAREST if not partly else Image.LANCZOS)
        a = np.asarray(a)
        if cut_out:
            a = np.where(a >= 128, 255, 0).astype(np.uint8)
        image = np.concatenate([np.asarray(colour), a[..., None]], axis=2)
    return image, f"{how}, around it {modes[1]} x {modes[0]}"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], allow_abbrev=False,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("dump", type=Path, help="a folder kr_play --dump-textures wrote")
    parser.add_argument("pack", type=Path, help="the pack's folder (made if missing)")
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--device", default="auto")
    parser.add_argument("--precision", default="auto", choices=("auto", "fp32", "fp16", "bf16"))
    parser.add_argument("--tile", type=int, default=0)
    parser.add_argument("--border", type=int, default=32)
    parser.add_argument("--size", type=int, default=0)
    parser.add_argument("--only", default="")
    parser.add_argument("--limit", type=int, default=0)
    parser.add_argument("--replace", action="store_true")
    args = parser.parse_args(argv)
    if args.tile and args.tile < 64:
        parser.error("--tile must be at least 64")
    if args.border < 0:
        parser.error("--border cannot be negative")

    try:
        import numpy as np
        from PIL import Image
        up = Upscaler(args.model, args.device, args.precision, args.tile)
    except ImportError as e:
        print(f"upscale_pack: {e}: torch, spandrel, numpy and Pillow are needed (a ComfyUI install has them)",
              file=sys.stderr)
        return 2
    except Exception as e:                      # unreadable, code in a .pth, an unknown architecture...
        print(f"upscale_pack: cannot use the model: {type(e).__name__}: {e}", file=sys.stderr)
        return 2
    size = args.size or up.scale
    if not 1 <= size <= up.scale:
        parser.error(f"--size must be from 1 to the model's scale, {up.scale}")

    names = sorted(p.name for p in args.dump.iterdir() if p.is_file() and pack_name(p.name) is not None)
    if args.only:
        wanted = {w.strip().lower() for w in args.only.split(",") if w.strip()}
        names = [n for n in names if n.lower() in wanted or n[-20:-4].lower() in wanted]
    if args.limit:
        names = names[:args.limit]
    uses = read_list(args.dump)
    args.pack.mkdir(parents=True, exist_ok=True)
    print(f"upscale_pack: {len(names)} textures in {args.dump}, {len(uses)} in its list; {up.name} on "
          f"{up.device.type} in {up.precision}, pieces of {up.tile}; images at {size}x", flush=True)

    counts = {"made": 0, "there": 0, "skipped": 0, "failed": 0}
    started = time.time()
    report = []
    for i, name in enumerate(names, 1):
        target = args.pack / name
        if target.exists() and not args.replace:
            counts["there"] += 1
            continue
        try:
            with Image.open(args.dump / name) as im:
                rgba = np.asarray(im.convert("RGBA"))
            t0 = time.time()
            image, how = make(up, np, Image, rgba, uses.get(name), args.border, size)
            if image is None:
                counts["skipped"] += 1
                report.append(f"{name}\tleft out: {how}")
                continue
            part = target.with_name(target.name + ".part")
            Image.fromarray(image, "RGBA").save(part, format="PNG")
            os.replace(part, target)
            counts["made"] += 1
            report.append(f"{name}\t{how}\t{time.time() - t0:.2f} s")
        except Exception as e:                  # one bad texture should not stop the rest
            counts["failed"] += 1
            report.append(f"{name}\tfailed: {e}")
            print(f"upscale_pack: {name}: {e}", file=sys.stderr, flush=True)
        if i % 25 == 0 or i == len(names):
            print(f"upscale_pack: {i}/{len(names)} ({counts['made']} made) in {time.time() - started:.0f} s",
                  flush=True)
    with open(args.pack / "upscaled.txt", "a", encoding="utf-8") as f:
        f.write(f"# {time.strftime('%Y-%m-%d %H:%M')} {up.name}, {up.precision}, images at {size}x, "
                f"border {args.border}\n")
        f.writelines(line + "\n" for line in report)
    print(f"upscale_pack: {counts['made']} made, {counts['there']} there already, {counts['skipped']} left out "
          f"(one colour or nothing visible), {counts['failed']} failed, in {time.time() - started:.0f} s")
    return 1 if counts["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
