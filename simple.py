# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""The idea of this compressor in its shortest working form: cut into squares, guess, store only the mistakes.

    python simple.py photo.png [q]        writes photo.png.simple and photo.png.simple.png, and prints the size

Made for reading, not for use. squares.py adds better guesses, colours that follow the brightness and its own number coder,
so its files are much smaller. The two cannot read each other's files.
"""
import lzma, struct, sys

import numpy as np
from PIL import Image

TO_YCC = np.array([[.299, .587, .114], [-.168736, -.331264, .5], [.5, -.418688, -.081312]])     # brightness and two colours


def cut(points):
    """Every 2x2 points -> their average, and 3 differences: top - bottom, left - right, one diagonal - the other."""
    a, b, c, d = points[::2, ::2], points[::2, 1::2], points[1::2, ::2], points[1::2, 1::2]
    return (a + b + c + d) / 4, np.stack([a + b - c - d, a - b + c - d, a - b - c + d]) / 4


def join(average, difference):
    """The opposite of cut: every square becomes 4 smaller ones."""
    tb, lr, dia = difference
    points = np.empty((2 * len(average), 2 * len(average)))
    points[::2, ::2], points[::2, 1::2] = average + tb + lr + dia, average + tb - lr - dia
    points[1::2, ::2], points[1::2, 1::2] = average - tb + lr - dia, average - tb - lr + dia
    return points


def guess(average):
    """Draw a smooth curve through the averages, and see which differences it would give."""
    for _ in range(2):                                          # once down the columns, once along the rows
        p = np.pad(average, ((2, 2), (0, 0)), mode="edge")
        before2, before, here, after, after2 = p[:-4], p[1:-3], p[2:-2], p[3:-1], p[4:]
        finer = np.empty((2 * len(average), average.shape[1]))
        finer[::2] = -.0234375 * before2 + .2265625 * before + .8671875 * here - .0703125 * after
        finer[1::2] = -.0234375 * after2 + .2265625 * after + .8671875 * here - .0703125 * before
        average = finer.T
    return cut(average)[1]


def rebuild(levels, q, numbers, truth=None):
    """From one square to single pixels. The writer gives `truth` and adds to the list `numbers`; the reader gives all `numbers`."""
    picture = numbers[0].astype(float)                          # the average of the whole square
    for level in range(levels):
        step = q / 2 ** (levels - 1 - level)                    # big squares are stored more exactly
        expected = guess(picture)                               # from the rebuilt picture, so writer and reader agree
        if truth:
            numbers.append(np.round((truth[level] - expected) / step).astype("<i4"))
        picture = join(picture, expected + numbers[level + 1] * step)
    return picture


def encode(rgb, q):
    height, width = rgb.shape[:2]
    levels = int(np.ceil(np.log2(max(height, width, 2))))
    square = np.pad(rgb, ((0, 2 ** levels - height), (0, 2 ** levels - width), (0, 0)), mode="edge") @ TO_YCC.T
    everything = []
    for channel in range(3):
        points, truth = square[..., channel], []
        for _ in range(levels):                                 # bottom up: the true differences of every level
            points, difference = cut(points)
            truth.insert(0, difference)
        numbers = [np.round(points).astype("<i4")]
        rebuild(levels, q, numbers, truth)                      # top down: store what the guesses missed
        everything += numbers
    return struct.pack("<HHd", height, width, q) + lzma.compress(b"".join(n.tobytes() for n in everything))


def decode(data):
    height, width, q = struct.unpack("<HHd", data[:12])
    levels, numbers = int(np.ceil(np.log2(max(height, width, 2)))), np.frombuffer(lzma.decompress(data[12:]), "<i4")
    shapes = [(1, 1)] + [(3, 2 ** level, 2 ** level) for level in range(levels)]
    channels = []
    for channel in np.split(numbers, 3):
        parts = np.split(channel, np.cumsum([np.prod(s) for s in shapes])[:-1])
        channels.append(rebuild(levels, q, [p.reshape(s) for p, s in zip(parts, shapes)]))
    rgb = np.stack(channels, -1) @ np.linalg.inv(TO_YCC).T
    return np.clip(np.round(rgb), 0, 255).astype(np.uint8)[:height, :width]


if __name__ == "__main__":
    name, q = sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 11       # smaller q = better quality, larger file
    photo = np.asarray(Image.open(name).convert("RGB"))
    data = encode(photo, q)
    open(name + ".simple", "wb").write(data)
    Image.fromarray(decode(data)).save(name + ".simple.png")
    print(f"{photo.nbytes / 1024:.0f} KB of pixels -> {len(data) / 1024:.1f} KB")
