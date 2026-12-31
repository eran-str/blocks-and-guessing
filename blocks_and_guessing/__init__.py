# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""Blocks and guessing: a small image compressor. encode and decode run in C (squares.c); squares.py is the same in Python."""
from .squares_fast import cores, decode, encode, read

__version__ = "2.3.0"
__all__ = ["encode", "decode", "read", "cores"]
