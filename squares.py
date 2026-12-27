# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""Image compressor: cut the picture into smaller and smaller squares, guess every cut, store only the mistakes.

    python squares.py encode photo.png photo.sqg --q 11              smaller q = better quality, larger file
    python squares.py decode photo.sqg back.png
    python squares.py decode photo.sqg small.png --smaller 1         half the width and height, reads only the start of the file
                                                 --sharp             with --smaller: sharper, but reads the whole file
                                                 --bits 10           finer pixel values, saved as a 16-bit PNG

This is the readable version. squares.c writes exactly the same files and is much faster (use it through squares_fast.py).
Fixed formulas, nothing learned. The writer and the reader run the same code (Codec.run), so their guesses always agree.
"""
import argparse, ctypes, struct, subprocess, zlib
from pathlib import Path

import numpy as np
from PIL import Image
from scipy.ndimage import uniform_filter

HERE = Path(__file__).resolve().parent
YCC = np.array([[.299, .587, .114], [-.168736, -.331264, .5], [.5, -.418688, -.081312]])     # brightness and two colours, as in JPEG
HEAD = "<cHHH"                # start of a file: 'S', height, width, 256 q
COLOUR_STEP = 1.5             # colours are rounded more coarsely than brightness
PLAIN = 4                     # the first levels have few numbers and use simple codes
FINE_STEP, DROP, SHIFT = 2, .35, .0525      # from this step on: numbers below .65 become 0, the others are pulled a little towards 0
WORTH = .06                   # writer only: error (in steps squared) that one bit must save
SIDE = 16                     # squares of 16x16 blocks without any stored number get one mark and are skipped


# ---------- whole numbers <-> bytes (number_coder.c) ----------

def library():
    source, lib = HERE / "number_coder.c", HERE / "__pycache__" / "number_coder.so"
    if not lib.exists() or lib.stat().st_mtime < source.stat().st_mtime:
        lib.parent.mkdir(exist_ok=True)
        subprocess.run(["gcc", "-O2", "-shared", "-fPIC", "-o", str(lib), str(source), "-lm"], check=True)
    c = ctypes.CDLL(str(lib))
    P, L, I, D = ctypes.c_void_p, ctypes.c_long, ctypes.c_int, ctypes.c_double
    for name, back, args in (("coder_new", P, [ctypes.c_char_p, L]), ("coder_end", L, [P]), ("coder_bytes", P, [P]), ("coder_free", None, [P]),
                             ("raw", L, [P, L, I]), ("plain", None, [P, P, L, I]), ("mark_all", None, [P, P, P, I, P, P, I, I]),
                             ("numbers", None, [P, P, P, D, D, P, P, I, I, I, I, I, I, P, I, I])):
        getattr(c, name).restype, getattr(c, name).argtypes = back, args
    return c


LIB = library()
address = lambda a: None if a is None else a.ctypes.data


class Coder:
    """Without data it writes; with data the same calls read instead."""

    def __init__(self, data=None):
        self.c = LIB.coder_new(data, len(data or b""))
        self.mark_counts = np.zeros((24, 2), np.uint32)

    def raw(self, value, bits):
        return LIB.raw(self.c, value, bits)

    def plain(self, k, tall, wide):
        """Large blocks: few numbers, simple codes."""
        s = self.raw(max(0, int(np.log2(np.abs(k).mean() + 1e-9) + .5)), 4)
        inside = np.ascontiguousarray(k[:tall, :wide])
        LIB.plain(self.c, inside.ctypes.data, inside.size, s)
        k[:tall, :wide] = inside

    def marks(self, marks, larger, bright):
        """larger = marks of the level before, bright = marks of the brightness at this level (for the colours)."""
        LIB.mark_all(self.c, address(marks), address(larger), 0 if larger is None else larger.shape[1], address(bright), address(self.mark_counts), *marks.shape)

    def numbers(self, k, near, far, tall, wide, parts, part, marks=None, wanted=None, shift=0):
        """Small blocks: codes that follow the finished numbers nearby (near, far).
        wanted: the writer changes k where a smaller number saves more bytes than it costs in error."""
        near, far, wanted = np.ascontiguousarray(near), np.ascontiguousarray(far), None if wanted is None else np.ascontiguousarray(wanted)
        LIB.numbers(self.c, address(k), address(wanted), shift, WORTH, address(near), address(far), *k.shape, tall, wide, parts, part,
                    address(marks), 0 if marks is None else marks.shape[1], SIDE)

    def bytes(self):
        n = LIB.coder_end(self.c)
        return ctypes.string_at(LIB.coder_bytes(self.c), n) if n else b""

    def __del__(self):
        LIB.coder_free(self.c)


# ---------- one cut: four squares <-> their average and three differences ----------

def halves(s):
    """Half differences of every block of 2x2 points: top - bottom, left - right, one diagonal - the other."""
    a, b, c, d = s[::2, ::2], s[::2, 1::2], s[1::2, ::2], s[1::2, 1::2]
    return np.stack([a + b - c - d, a - b + c - d, a - b - c + d]) / 4


def join(m, h):
    """The opposite: averages and half differences -> four times as many points."""
    new = np.empty((2 * m.shape[0], 2 * m.shape[1]))
    new[::2, ::2], new[::2, 1::2] = m + h[0] + h[1] + h[2], m + h[0] - h[1] - h[2]
    new[1::2, ::2], new[1::2, 1::2] = m - h[0] + h[1] - h[2], m - h[0] - h[1] + h[2]
    return new


def even(s):
    """Repeat the last row / column if their number is odd, so that a cut-off block averages only its visible parts."""
    return np.pad(s, ((0, s.shape[0] % 2), (0, s.shape[1] % 2)), mode="edge")


# ---------- guesses ----------

def interpolate(s):
    """Twice as many points in both directions, on a smooth (cubic) curve through the averages."""
    w = (-.0234375, .2265625, .8671875, -.0703125)
    for _ in range(2):
        p, n = np.pad(s, ((2, 2), (0, 0)), mode="edge"), len(s)
        new = np.empty((2 * n, s.shape[1]))
        new[::2] = sum(c * p[i:i + n] for i, c in enumerate(w))
        new[1::2] = sum(c * p[4 - i:4 - i + n] for i, c in enumerate(w))
        s = new.T
    return s


def at(x, dy, dx, mode="constant"):
    """The neighbour dy rows down and dx columns to the right."""
    h, w = x.shape
    return np.pad(x, 1, mode=mode)[1 + dy:1 + dy + h, 1 + dx:1 + dx + w]


def side_guess(mean, h, cubic, j):
    """Blocks whose 4 neighbours are finished: trust the direction in which the picture changes least."""
    if j:
        mean, h, cubic = mean.T, h.T, cubic.T
    along, across = (at(h, 0, -1) + at(h, 0, 1)) / 2, (at(mean - h, -1, 0) - at(mean + h, 1, 0)) / 6
    change = lambda dy, dx: np.abs(at(mean, dy, dx, "edge") - mean)
    side, down = change(0, -1) + change(0, 1) + 1, change(-1, 0) + change(1, 0) + 1
    g = (along * down + across * side) / (side + down)
    g[[0, -1]], g[:, [0, -1]] = cubic[[0, -1]], cubic[:, [0, -1]]
    return g.T if j else g


def diagonal_guess(h):
    """From the finished top/bottom and left/right differences around the block."""
    return .1484375 * (at(h[0], 0, -1, "edge") - at(h[0], 0, 1, "edge") + at(h[1], -1, 0, "edge") - at(h[1], 1, 0, "edge")) / 2


def follow_brightness(y, rec, correction):
    """Colour correction = brightness correction x how colour followed brightness in the finished 3x3 points around."""
    f = lambda x: uniform_filter(x, 3, mode="nearest")
    return np.clip((f(y * rec) - f(y) * f(rec)) / (f(y * y) - f(y) ** 2 + 20), -1.5, 1.5) * correction


# ---------- the levels ----------

class Channel:
    """What the writer and the reader both know about brightness or one colour so far."""

    def __init__(self, pyramid=None):
        self.rec, self.size, self.marks = np.zeros((1, 1)), np.zeros((3, 1, 1)), None      # points, absolute stored numbers and marks of the last level
        self.pyramid = pyramid                                                             # writer only: the true averages of every level


class Codec:
    """chosen = None: the writer looks for the best numbers, or the reader reads them. Otherwise the writer stores the numbers in `chosen`."""

    def __init__(self, height, width, q, smaller=0, chosen=None):
        self.height, self.width, self.q, self.chosen = height, width, q, chosen
        self.levels = max(5, int(np.ceil(np.log2(max(height, width)))))      # one square covers the whole picture
        self.open = self.levels - min(smaller, self.levels)
        self.found = {}                                                      # stored numbers by (channel, level, direction)

    def grid(self, l):
        """Visible blocks at level l."""
        return -(-self.height // 2 ** (self.levels - l)), -(-self.width // 2 ** (self.levels - l))

    def run(self, coder, planes=None):
        """Write (planes given) or read. Returns the three rebuilt planes."""
        self.coder, self.writing, self.bright = coder, planes is not None, None
        self.channels = [self.start(plane) for plane in (planes or [None] * 3)]
        for l in range(self.open):              # sorted by level, so the start of the file is a complete small picture
            for c in range(3):
                self.level(c, l)
        return [channel.rec for channel in self.channels]

    def start(self, plane):
        """One average for the whole picture."""
        value, pyramid = 0, None
        if plane is not None:
            pyramid = [plane]
            for _ in range(self.levels):
                s = even(pyramid[0])
                pyramid.insert(0, (s[::2, ::2] + s[::2, 1::2] + s[1::2, ::2] + s[1::2, 1::2]) / 4)
            value = int(np.clip(np.round(pyramid[0][0, 0]), -128, 255)) + 128
        channel = Channel(pyramid)
        channel.rec[0, 0] = self.coder.raw(value, 9) - 128
        return channel

    def mark_squares(self, c, l, shape):
        """1 for every square of SIDE x SIDE blocks in which all three directions store only zeros."""
        marks = np.zeros((-(-shape[0] // SIDE), -(-shape[1] // SIDE)), np.int32)
        if self.chosen:
            used = np.zeros((marks.shape[0] * SIDE, marks.shape[1] * SIDE), bool)
            for j in range(3):
                used[:shape[0], :shape[1]] |= self.chosen[c, l, j] != 0
            marks[:] = ~used.reshape(marks.shape[0], SIDE, marks.shape[1], SIDE).any((1, 3))
        self.coder.marks(marks, self.channels[c].marks, self.channels[0].marks if c else None)
        self.channels[c].marks = marks
        return marks

    def level(self, c, l):
        """Cut every block in four: guess the three differences, then correct them with stored numbers.
        A block whose lower (right) half is outside the picture has no top/bottom (left/right) difference and no diagonal."""
        channel = self.channels[c]
        rec, up, shape = channel.rec, channel.size, channel.rec.shape
        step = self.q / 2 ** (self.levels - 1 - l)
        fine, plain, split = step >= FINE_STEP, l < PLAIN, l >= PLAIN and not c      # split: half of the blocks first, the rest with better guesses
        step, shift = step * (COLOUR_STEP if c else 1), SHIFT if fine else 0
        choosing = self.writing and not self.chosen
        truth = halves(even(channel.pyramid[l + 1])) if self.writing else None
        base = cubic = halves(interpolate(rec))
        if c:
            points, extra, bright_size = self.bright
            base = cubic + follow_brightness(points, rec, extra)
        marks = None if plain or choosing else self.mark_squares(c, l, shape)
        if l:
            up = up.repeat(2, 1).repeat(2, 2)[:, :shape[0], :shape[1]]
        rows, columns = self.grid(l + 1)
        h, size = np.zeros((3, *shape)), np.zeros((3, *shape))
        late = (np.add.outer(np.arange(shape[0]), np.arange(shape[1])) % 2).astype(bool)
        for j in range(3):                      # top/bottom, left/right, diagonal
            tall, wide = rows // 2 if j != 1 else shape[0], columns // 2 if j != 0 else shape[1]
            parts, k = 2 if split and j < 2 else 1, np.zeros(shape, np.int32)
            for part in range(parts):
                now = late == part if parts == 2 else np.ones(shape, bool)
                now[tall:], now[:, wide:] = False, False
                g = side_guess(rec, h[j], cubic[j], j) if part else diagonal_guess(h) if split and j == 2 else base[j]
                if self.writing:                # the mistake of the guess, in steps
                    r = truth[j] - g
                    k[now] = (np.sign(r) * np.floor(np.abs(r) / step + (DROP if fine else .5)))[now]
                if plain:
                    self.coder.plain(k, tall, wide)
                else:
                    near = np.zeros(shape)
                    for i in range(j):
                        near = near + size[i] + .5 * (at(size[i], -1, 0) + at(size[i], 0, -1) + at(size[i], 0, 1) + at(size[i], 1, 0))
                    far = up[j] + .3 * up.sum(0) + 1.5 * np.abs(g) / step + (.7 * bright_size[j] if c else 0)
                    if self.chosen:
                        k[:] = self.chosen[c, l, j]
                    self.coder.numbers(k, near, far, tall, wide, parts, part, marks, r / step if choosing else None, shift)
                h[j][now] = (g + np.sign(k) * (np.abs(k) - shift) * step)[now]
            size[j], self.found[c, l, j] = np.abs(k), k
        if not c:
            self.bright = rec, h - cubic, size
        channel.size, channel.rec = size, join(rec, h)[:rows, :columns]


# ---------- pictures ----------

def finish(planes_or_values, bits=8):
    """Pixel values 0-255 as uint8, or for bits > 8 as floats in finer steps (10 bits: 85, 85.25, 85.5, ...)."""
    values = np.clip(planes_or_values, 0, 255)
    return np.round(values).astype(np.uint8) if bits == 8 else np.round(values * 2 ** (bits - 8)) / 2 ** (bits - 8)


def to_picture(planes, bits=8):
    return finish(np.stack(planes, -1) @ np.linalg.inv(YCC).T, bits)


def encode(picture, q=11):
    """uint8 height x width x 3 -> bytes, and the picture the reader will show. q = rounding step of the smallest squares."""
    if picture.dtype != np.uint8 or picture.ndim != 3 or picture.shape[2] != 3 or not 1 <= min(picture.shape) <= max(picture.shape) <= 65535 or not .25 <= q < 256:
        raise ValueError("needs a uint8 array of height x width x 3, sides of 1 to 65535 pixels and q from 0.25 to 255")
    (height, width), q16 = picture.shape[:2], round(q * 256)
    planes, coder = list(np.moveaxis(picture.astype(float) @ YCC.T, -1, 0)), Coder()
    first = Codec(height, width, q16 / 256)
    first.run(Coder(), planes)                  # first run: choose the numbers; second run: write marks and numbers
    done = Codec(height, width, q16 / 256, chosen=first.found).run(coder, planes)
    return struct.pack(HEAD, b"S", height, width, q16) + coder.bytes(), to_picture(done)


def decode(data, smaller=0, bits=8):
    """smaller = 1: half the width and height, 2: a quarter, ... bits = 10: finer values, as floats."""
    n = struct.calcsize(HEAD)
    if len(data) < n or data[:1] != b"S":
        raise ValueError("not a .sqg file")
    _, height, width, q16 = struct.unpack(HEAD, data[:n])
    return to_picture(Codec(height, width, q16 / 256, smaller).run(Coder(data[n:])), bits)


def decode_sharp(data, smaller=1, bits=8):
    """A smaller picture that uses the whole file: the one whose smooth enlargement is closest to the full picture."""
    def best_fit(small, large):
        enlarge = np.asarray(Image.fromarray(np.eye(small, dtype=np.float32)).resize((small, large), Image.BICUBIC), float)
        return np.linalg.pinv(enlarge)
    full = decode(data).astype(float)
    down, across = (best_fit(-(-n // 2 ** smaller), n) for n in full.shape[:2])
    return finish(np.einsum("ab,bcd,ec->aed", down, full, across, optimize=True), bits)


def save(picture, path, bits=8):
    """uint8 pictures: any format. Finer values: a 16-bit PNG, written here because Pillow cannot write these in colour."""
    if picture.dtype == np.uint8:
        return Image.fromarray(picture).save(path)
    if Path(path).suffix.lower() != ".png":
        raise SystemExit("finer values can only be saved as .png")
    rows = np.round(picture / 255 * 65535).astype(">u2")
    chunk = lambda name, body: struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", rows.shape[1], rows.shape[0], 16, 2, 0, 0, 0)) + chunk(b"sBIT", bytes([bits] * 3))
                           + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + row.tobytes() for row in rows), 6)) + chunk(b"IEND", b""))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("command", choices=("encode", "decode"))
    p.add_argument("source", type=Path)
    p.add_argument("target", type=Path)
    p.add_argument("--q", type=float, default=11, help="smaller = better quality")
    p.add_argument("--smaller", type=int, default=0, help="1 = half the width, 2 = a quarter, ...")
    p.add_argument("--sharp", action="store_true", help="with --smaller: use the whole file for a sharper small picture")
    p.add_argument("--bits", type=int, default=8, choices=(8, 10, 12), help="10: finer pixel values, saved as a 16-bit PNG")
    a = p.parse_args()
    if a.command == "encode":
        data, _ = encode(np.asarray(Image.open(a.source).convert("RGB")), a.q)
        a.target.write_bytes(data)
        print(f"{len(data) / 1024:.2f} KB")
    else:
        save((decode_sharp if a.sharp and a.smaller else decode)(a.source.read_bytes(), a.smaller, a.bits), a.target, a.bits)


if __name__ == "__main__":
    main()
