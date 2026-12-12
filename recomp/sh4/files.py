"""Load standalone SH-4 images and check planned outputs before writing."""

import os
import stat

from .analysis import Binary


def read_image(path, base):
    """Require room for an instruction and an image that fits its 32-bit mapping."""
    if not 0 <= base <= 0xFFFFFFFF or base & 1:
        raise ValueError("--base must be an even 32-bit address")
    with open(path, "rb") as stream:
        size = os.fstat(stream.fileno()).st_size
        if size < 2:
            raise ValueError("image must contain at least one 16-bit instruction")
        if base + size > 1 << 32:
            raise ValueError("image crosses the 32-bit address limit")
        data = stream.read()
        if len(data) != size:
            raise ValueError("image size changed during the read")
    return Binary(data, base)


def check_outputs(inputs, outputs):
    """Refuse aliases before writing the first file. Allow an ordinary report to be refreshed."""
    protected = [os.stat(path) for path in inputs if path is not None]
    seen = set()
    for path in outputs:
        if path is None:
            continue
        try:
            info = os.stat(path)
        except FileNotFoundError:
            if os.path.lexists(path):
                raise ValueError(f"output is a dangling link: {path}")
            continue
        if stat.S_ISDIR(info.st_mode):
            raise ValueError(f"output is a directory: {path}")
        if any(os.path.samestat(info, source) for source in protected):
            raise ValueError(f"output points to an input file: {path}")
        identity = info.st_dev, info.st_ino
        if identity in seen:
            raise ValueError(f"two outputs point to the same file: {path}")
        seen.add(identity)
