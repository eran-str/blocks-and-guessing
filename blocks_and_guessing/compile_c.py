# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""Compiles squares.c into a library. Used by setup.py, and by squares_fast.py when it runs from the source folder."""
import os
import subprocess
import sys
from pathlib import Path

SOURCE = Path(__file__).resolve().parent / "squares.c"
NAME = {"win32": "squares_c.dll", "darwin": "squares_c.dylib"}.get(sys.platform, "squares_c.so")


def compile_c(target):
    flags = ["-O3", "-ffp-contract=off",                    # -ffp-contract=off keeps every rounding equal everywhere
             "-fno-trapping-math", "-shared"]               # -fno-trapping-math: same results, about 5% faster
    if sys.platform == "win32":
        flags += ["-fopenmp", "-static"]                    # needs MinGW gcc
    elif sys.platform != "darwin":
        flags += ["-fopenmp", "-fPIC"]                      # Apple's compiler has no OpenMP: one core on a Mac
    Path(target).parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([os.environ.get("CC", "gcc"), *flags, "-o", str(target), str(SOURCE), "-lm"], check=True)
