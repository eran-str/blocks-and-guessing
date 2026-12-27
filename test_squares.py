# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""Do squares.py and squares.c write the same files and show the same pictures? python test_squares.py"""
from pathlib import Path

import numpy as np
from PIL import Image

import squares as P
import squares_fast as C

photo = np.asarray(Image.open(Path(__file__).resolve().parent / "images" / "growing.png").convert("RGB"))[330:586, 1200:1584]
random = np.random.default_rng(1)
CASES = [("photo", photo, q) for q in (.5, 2.5, 5, 11, 23, 60)]
CASES += [(f"photo {h}x{w}", photo[:h, :w], 11) for h, w in ((1, 1), (1, 2), (2, 1), (3, 3), (1, 77), (90, 1), (31, 33), (129, 200), (255, 257))]
CASES += [("noise", random.integers(0, 256, (120, 90, 3), dtype=np.uint8), q) for q in (1, 11, 100)] + [("one colour", np.full((70, 100, 3), 200, np.uint8), 11)]


def check(name, picture, q):
    (data, shown), (data2, shown2) = P.encode(picture, q), C.encode(picture, q)
    assert data == data2, "different files"
    assert np.array_equal(shown, shown2), "different pictures"
    for smaller in (0, 1, 2):
        a, b = P.decode(data, smaller), C.decode(data, smaller)
        assert np.array_equal(a, b), f"different when opened, smaller = {smaller}"
        assert smaller or np.array_equal(a, shown), "the reader does not see what the writer saw"
    error = np.sqrt(((shown.astype(float) - picture) ** 2).mean())
    print(f"ok  {name:14} q {q:<5} {len(data):7} bytes   error {error:.2f}")


if __name__ == "__main__":
    for case in CASES:
        check(*case)
    print(f"{len(CASES)} cases, C and Python identical")
