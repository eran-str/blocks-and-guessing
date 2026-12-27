# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""The compressor of squares.py with everything in C (squares.c). Same files, same pictures, much faster.

    python squares_fast.py encode photo.png photo.sqg --q 11
    python squares_fast.py decode photo.sqg back.png [--smaller 1]
"""
import argparse, ctypes, subprocess
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
FLAGS = ["-O3", "-march=native", "-ffp-contract=off"]      # the last one keeps every rounding equal to the Python version
WORTH = .06                                                # as in squares.py


def library():
    source, lib = HERE / "squares.c", HERE / "__pycache__" / "squares.so"
    if not lib.exists() or lib.stat().st_mtime < source.stat().st_mtime:
        lib.parent.mkdir(exist_ok=True)
        subprocess.run(["gcc", *FLAGS, "-shared", "-fPIC", "-o", str(lib), str(source), "-lm"], check=True)
    c = ctypes.CDLL(str(lib))
    P, L, I, D = ctypes.c_void_p, ctypes.c_long, ctypes.c_int, ctypes.c_double
    for name, back, args in (("squares_encode", L, [P, I, I, D, D, P, P]), ("squares_decode", L, [ctypes.c_char_p, L, I, P]),
                             ("squares_size", I, [ctypes.c_char_p, L, I, P, P]), ("squares_free", None, [P])):
        getattr(c, name).restype, getattr(c, name).argtypes = back, args
    return c


LIB = library()


def encode(picture, q, worth=WORTH):
    """uint8 HxWx3 -> bytes, and the picture the decoder will show."""
    if picture.dtype != np.uint8 or picture.ndim != 3 or picture.shape[2] != 3:
        raise ValueError("needs a uint8 array of height x width x 3")
    picture = np.ascontiguousarray(picture)
    back, out = np.empty_like(picture), ctypes.c_void_p()
    n = LIB.squares_encode(picture.ctypes.data, *picture.shape[:2], q, worth, ctypes.byref(out), back.ctypes.data)
    if n < 0:
        raise ValueError("sides must be 1 to 65535 pixels and q 0.25 to 255")
    data = ctypes.string_at(out, n)
    LIB.squares_free(out)
    return data, back


def read(data, smaller=0):
    """The picture at 1 / 2^smaller of the width, and how many bytes of the file that needed."""
    height, width = ctypes.c_int(), ctypes.c_int()
    if LIB.squares_size(data, len(data), smaller, ctypes.byref(height), ctypes.byref(width)):
        raise ValueError("not a file of this kind")
    picture = np.empty((height.value, width.value, 3), np.uint8)
    return picture, LIB.squares_decode(data, len(data), smaller, picture.ctypes.data)


def decode(data, smaller=0):
    return read(data, smaller)[0]


def main():
    p = argparse.ArgumentParser()
    p.add_argument("command", choices=("encode", "decode"))
    p.add_argument("source", type=Path)
    p.add_argument("target", type=Path)
    p.add_argument("--q", type=float, default=11, help="smaller = better quality")
    p.add_argument("--smaller", type=int, default=0, help="1 = half the width, 2 = a quarter, ...")
    a = p.parse_args()
    if a.command == "encode":
        data, _ = encode(np.asarray(Image.open(a.source).convert("RGB")), a.q)
        a.target.write_bytes(data)
        print(f"{len(data) / 1024:.2f} KB")
    else:
        Image.fromarray(decode(a.source.read_bytes(), a.smaller)).save(a.target)


if __name__ == "__main__":
    main()
