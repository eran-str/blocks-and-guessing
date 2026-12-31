# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""Do squares.py and squares.c write the same files and show the same pictures, on every kind of computer?

    pip install .
    python tests/test_squares.py
"""
import hashlib
from multiprocessing import Pool
from pathlib import Path

import numpy as np
from PIL import Image

from blocks_and_guessing import squares as P
from blocks_and_guessing import squares_fast as C

IMAGE = Path(__file__).resolve().parent.parent / "images" / "growing.png"
photo = np.asarray(Image.open(IMAGE).convert("RGB"))[330:586, 1200:1584]
random = np.random.default_rng(1)
SHAPES = (1, 1), (1, 2), (2, 1), (3, 3), (1, 77), (90, 1), (31, 33), (129, 200), (255, 257)
CASES = [("photo", photo, q, -1) for q in (.5, 2.5, 6.5, 11, 23, 60)]
CASES += [("exact copy", photo, 2.5, 0), ("off by at most 2", photo, 6.5, 2)]
CASES += [(f"photo {h}x{w}", photo[:h, :w], 6.5, most) for h, w in SHAPES for most in (-1, 0)]
noise = random.integers(0, 256, (120, 90, 3), dtype=np.uint8)
CASES += [("noise", noise, q, most) for q in (1, 11, 100) for most in (-1, 0)]
CASES += [("one colour", np.full((70, 100, 3), 200, np.uint8), 6.5, -1)]


ALL_FILES = "059f573b2218c953"  # fingerprint of all files together: must be the same on every computer


def check(case):
    name, picture, q, most = case
    (data, shown), (data2, shown2) = P.encode(picture, q, most), C.encode(picture, q, most)
    assert data == data2, f"{name}: different files"
    assert np.array_equal(shown, shown2), f"{name}: different pictures"
    for halvings in (0, 1, 2):
        a, b = P.decode(data, halvings), C.decode(data, halvings)
        assert np.array_equal(a, b), f"{name}: different when opened, halvings = {halvings}"
        assert halvings or np.array_equal(a, shown), f"{name}: the reader does not see what the writer saw"
    worst = np.abs(shown.astype(int) - picture).max()
    assert most < 0 or worst <= most, f"{name}: a pixel is off by {worst}"
    line = f"ok  {name:17} q {q:<5} most {most:2} {len(data):7} bytes, largest error {worst}"
    return line, data


if __name__ == "__main__":
    files = hashlib.sha256()
    with Pool() as pool:
        for line, data in pool.imap(check, CASES):
            print(line)
            files.update(data)
    print(f"{len(CASES)} cases, C and Python identical")
    assert files.hexdigest()[:16] == ALL_FILES, f"the files differ from those of other computers: {files.hexdigest()[:16]}"
    print("and the same files as on other computers")
