# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""squares.c from Python: the same commands, files and pictures as squares.py, in milliseconds.

An installed package contains the compiled C code. From the source folder it is compiled on first use.
"""
import ctypes
from pathlib import Path

import numpy as np

from . import squares
from .compile_c import NAME, SOURCE, compile_c


def library():
    lib = SOURCE.parent / NAME
    if not lib.exists():
        lib = SOURCE.parent / "__pycache__" / NAME
        if not lib.exists() or lib.stat().st_mtime < SOURCE.stat().st_mtime:
            compile_c(lib)
    c = ctypes.CDLL(str(lib))
    pointer, size, number, real = ctypes.c_void_p, ctypes.c_int64, ctypes.c_int, ctypes.c_double
    for name, back, args in (
        ("squares_encode", size, [pointer, number, number, real, number, pointer, pointer]),
        ("squares_decode", size, [ctypes.c_char_p, size, number, pointer]),
        ("squares_size", number, [ctypes.c_char_p, size, number, pointer, pointer]),
        ("squares_free", None, [pointer]),
        ("squares_cores", None, [number]),
    ):
        getattr(c, name).restype, getattr(c, name).argtypes = back, args
    return c


LIB = library()


def cores(number):
    """How many processor cores to use. Without this: up to 4. (On a Mac always 1.)"""
    LIB.squares_cores(number)


def encode(rgb, q=6.5, most=-1):
    """rgb: uint8 array of height x width x 3. q: smaller = better quality, larger file.
    most: largest allowed error of any pixel value, 0 = exact copy, -1 = no promise.
    Returns the file, and the picture the reader will see."""
    if rgb.dtype != np.uint8 or rgb.ndim != 3 or rgb.shape[2] != 3:
        raise ValueError("needs a uint8 array of height x width x 3")
    rgb = np.ascontiguousarray(rgb)
    shown, out = np.empty_like(rgb), ctypes.c_void_p()
    n = LIB.squares_encode(rgb.ctypes.data, *rgb.shape[:2], q, most, ctypes.byref(out), shown.ctypes.data)
    if n < 0:
        raise ValueError("sides must be 1 to 65535, q 0.25 to 255, most -1 to 100 (or there is not enough memory)")
    data = ctypes.string_at(out, n)
    LIB.squares_free(out)
    return data, shown


def read(data, halvings=0):
    """The picture, and how many bytes of the file it needed."""
    height, width = ctypes.c_int(), ctypes.c_int()
    if LIB.squares_size(data, len(data), halvings, ctypes.byref(height), ctypes.byref(width)):
        raise ValueError("not a .sqg file of version 2.3")
    rgb = np.empty((height.value, width.value, 3), np.uint8)
    used = LIB.squares_decode(data, len(data), halvings, rgb.ctypes.data)
    if used < 0:
        raise MemoryError("not enough memory")
    return rgb, used


def decode(data, halvings=0):
    """The picture in this file. halvings = 1: half the width and height, 2: a quarter, ..."""
    return read(data, halvings)[0]


def main():
    squares.main(encode, decode)
