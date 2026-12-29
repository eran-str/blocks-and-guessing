# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""squares.c from Python: the same commands, files and pictures as squares.py, in milliseconds.

    python squares_fast.py encode photo.png photo.sqg [--q 6.5] [--most 0]
    python squares_fast.py decode photo.sqg back.png [--halvings 1]

The C code is compiled on first use. It works on up to 4 cores; set OMP_NUM_THREADS to change that.
"""
import ctypes
import os
import subprocess
from pathlib import Path

import numpy as np

import squares

HERE = Path(__file__).resolve().parent
FLAGS = ["-O3", "-march=native", "-ffp-contract=off", "-fopenmp"]       # -ffp-contract=off keeps every rounding equal
os.environ.setdefault("OMP_NUM_THREADS", str(min(4, os.cpu_count() or 1)))


def library():
    source, lib = HERE / "squares.c", HERE / "__pycache__" / "squares.so"
    if not lib.exists() or lib.stat().st_mtime < source.stat().st_mtime:
        lib.parent.mkdir(exist_ok=True)
        subprocess.run(["gcc", *FLAGS, "-shared", "-fPIC", "-o", str(lib), str(source), "-lm"], check=True)
    c = ctypes.CDLL(str(lib))
    P, L, I, D = ctypes.c_void_p, ctypes.c_long, ctypes.c_int, ctypes.c_double
    for name, back, args in (("squares_encode", L, [P, I, I, D, I, P, P]), ("squares_decode", L, [ctypes.c_char_p, L, I, P]),
                             ("squares_size", I, [ctypes.c_char_p, L, I, P, P]), ("squares_free", None, [P])):
        getattr(c, name).restype, getattr(c, name).argtypes = back, args
    return c


LIB = library()


def encode(rgb, q=6.5, most=-1):
    """uint8 array of height x width x 3 -> the file, and the picture the reader will see."""
    if rgb.dtype != np.uint8 or rgb.ndim != 3 or rgb.shape[2] != 3:
        raise ValueError("needs a uint8 array of height x width x 3")
    rgb = np.ascontiguousarray(rgb)
    shown, out = np.empty_like(rgb), ctypes.c_void_p()
    n = LIB.squares_encode(rgb.ctypes.data, *rgb.shape[:2], q, most, ctypes.byref(out), shown.ctypes.data)
    if n < 0:
        raise ValueError("sides must be 1 to 65535, q 0.25 to 255, most -1 to 100")
    data = ctypes.string_at(out, n)
    LIB.squares_free(out)
    return data, shown


def read(data, halvings=0):
    """The picture, and how many bytes of the file it needed."""
    height, width = ctypes.c_int(), ctypes.c_int()
    if LIB.squares_size(data, len(data), halvings, ctypes.byref(height), ctypes.byref(width)):
        raise ValueError("not a .sqg file of version 2")
    rgb = np.empty((height.value, width.value, 3), np.uint8)
    return rgb, LIB.squares_decode(data, len(data), halvings, rgb.ctypes.data)


def decode(data, halvings=0):
    """The picture in this file. halvings = 1: half the width and height, 2: a quarter, ..."""
    return read(data, halvings)[0]


if __name__ == "__main__":
    squares.main(encode, decode)
