# Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0
"""Image compressor, version 2.3: cut the picture into smaller and smaller squares, guess every cut, store only what the
guess missed.

    encode:  1. bottom up, once:  cut()      pixels -> averages of 2x2 -> of 4x4 -> ... and the true differences
             2. top down, once:   rebuild()  guess the differences of every square, store the mistakes, join
    decode:     top down, once:   rebuild()  the same function: it reads the mistakes instead of storing them

    python squares.py encode photo.png photo.sqg [--q 6.5] [--most 0]     smaller q = better quality, larger file
    python squares.py decode photo.sqg back.png [--halvings 1]            1 = half the width and height, 2 = a quarter

This is the version for reading; a photo takes several seconds. squares.c has the same functions in the same order, writes
the same files and takes milliseconds. squares_fast.py uses it from Python.

Writer and reader must make exactly the same guesses. That is why everything uses 32-bit floats and why the order of every
sum matters.
"""
import argparse
import math
import struct
from pathlib import Path

import numpy as np
from PIL import Image

F = np.float32

# The settings. "Writer only" ones can change without making old files unreadable.
COLOUR_STEP = F(1.5)    # colours are rounded more coarsely than brightness
SMALLEST = F(1.45)      # so are the smallest squares (the next size by the root of this): the eye notices it least there
PULL = F(.0525)         # stored numbers are pulled a little towards 0, where most true values are
WORTH = F(.02)          # writer only: error (in steps squared) that one bit must save
CONTRAST = F(10)        # writer only: a bit must save twice as much at this contrast, mistakes are hidden there
QUIET = F(.8)           # writer only: a square is empty if the smooth guess misses by less (in steps)
MEMORY = 127            # a chance follows about this many of the last answers
CARRY = 12              # a new level trusts the chances of the level before like this many answers
SIDE = 16               # empty squares are marked in groups of 16x16
STRIP = 64              # every 64 rows of squares are stored apart, so that several cores can work at once (in C)
TOP, GROUPS = 14, 63    # numbers up to 14 are coded one by one, in 63 groups with their own chances
HEAD = "<cHHHB"         # start of a file: '3', height, width, 256 q, most + 1


# ==================== 1. yes/no answers <-> bytes (arithmetic coder) ====================

RATE = [131072 // (2 * i + 3) for i in range(256)]                              # how far one answer moves a chance
COST = [int(.5 - 65536 * math.log2((i + .5) / 4096)) for i in range(4096)]      # price of an answer, in 1/65536 bit


class Coder:
    """Without data it writes, with data the same calls read."""

    def __init__(self, data=None):
        self.writing = data is None
        self.low, self.high = 0, 0xffffffff
        self.bytes, self.at, self.value = bytearray(), 0, 0
        if not self.writing:
            self.bytes, self.at, self.value = data, 4, int.from_bytes(data[:4].ljust(4, b"\0"), "big")


def new_chances(*shape):
    """A chance is [yes, seen]: how likely "yes" is (of 65536), and after how many answers."""
    return np.broadcast_to([32768, 0], (*shape, 2)).tolist()


def code(coder, answer, yes):
    """The range low..high is divided in proportion to the chance; the answer picks one part.
    Writer: give the answer. Reader: get it."""
    middle = coder.low + ((coder.high - coder.low) * yes >> 16)
    if not coder.writing:
        answer = coder.value <= middle
    if answer:
        coder.high = middle
    else:
        coder.low = middle + 1
    while (coder.low ^ coder.high) < 1 << 24:                                   # the first byte is certain
        if coder.writing:
            coder.bytes.append(coder.high >> 24)
        else:
            byte = coder.bytes[coder.at] if coder.at < len(coder.bytes) else 0
            coder.value = (coder.value << 8 & 0xffffffff) | byte
            coder.at += 1
        coder.low = coder.low << 8 & 0xffffffff
        coder.high = (coder.high << 8 & 0xffffffff) | 255
    return answer


def learn(coder, answer, chance):
    """The same, with a chance that learns from every answer."""
    yes, seen = chance
    answer = code(coder, answer, yes)
    yes += ((65535 if answer else 0) - yes) * RATE[seen] >> 16
    chance[:] = min(max(yes, 32), 65503), min(seen + 1, MEMORY)
    return answer


def code_number(coder, number, chance, group):
    """A whole number: "more than 0? more than 1? ..." up to 14, then the rest as (number of digits, digits), then the
    sign."""
    size, n = abs(number), 0
    while n < TOP and learn(coder, size > n, chance[n][group]):
        n += 1
    if n == TOP:
        rest, value, digits = size - TOP + 1, 1, 0
        while digits < 24 and learn(coder, rest >> (digits + 1) > 0, chance[TOP][digits]):
            digits += 1
        for i in reversed(range(digits)):
            value = value << 1 | code(coder, rest >> i & 1, 32768)
        n += value - 1
    return -n if n and code(coder, number < 0, 32768) else n


CODED = [float(F(n) - PULL) if n else 0. for n in range(TOP + 1)]               # what the reader makes of a number


def choose(wanted, chance, group, worth):
    """Writer only: a smaller number than the nearest one, if it saves more bits than it costs in error."""
    size, bits, best, pick = abs(wanted), 0, math.inf, 0
    nearest = int(size + .5 + float(PULL))
    if nearest > TOP:
        return -nearest if wanted < 0 else nearest
    for n in range(nearest + 1):
        yes = chance[n][group][0] >> 4 if n < TOP else 0
        miss = size - CODED[n]
        price = miss * miss + worth * (bits + COST[4095 - yes] / 65536 + (n > 0))
        if price < best:
            best, pick = price, n
        bits += COST[yes] / 65536
    return -pick if wanted < 0 else pick


# ==================== 2. grids of values ====================
# (squares.c manages its memory here; in Python numpy does that)

def shifted(values, down, right, outside="edge"):
    """The neighbours `down` rows lower and `right` columns to the right. Beyond the edges: the last value, or 0 with
    outside="constant"."""
    height, width = values.shape
    return np.pad(values, 2, mode=outside)[2 + down:2 + down + height, 2 + right:2 + right + width]


def enlarged(values, height, width):
    """Every value repeated for the 2x2 smaller squares that came out of it."""
    return values.repeat(2, -2).repeat(2, -1)[..., :height, :width]


# ==================== 3. one cut: four points <-> their average and three differences ====================

def cut(points):
    """The differences: top - bottom, left - right, one diagonal - the other.
    A last row or column without a partner is compared with itself."""
    height, width = points.shape
    points = np.pad(points, ((0, height % 2), (0, width % 2)), mode="edge")
    a, b, c, d = points[::2, ::2], points[::2, 1::2], points[1::2, ::2], points[1::2, 1::2]
    return (a + b + c + d) / 4, np.stack([a + b - c - d, a - b + c - d, a - b - c + d]) / 4


def join(average, difference, height, width):
    """The opposite of cut: every square becomes 4 smaller ones."""
    tb, lr, di = difference
    points = np.empty((2 * average.shape[0], 2 * average.shape[1]), F)
    points[::2, ::2] = average + tb + lr + di
    points[::2, 1::2] = average + tb - lr - di
    points[1::2, ::2] = average - tb + lr - di
    points[1::2, 1::2] = average - tb - lr + di
    return points[:height, :width]


# ==================== 4. guesses ====================

def guess(points):
    """Draw a smooth curve through the averages, and see which differences it would give."""
    for _ in range(2):  # once down the columns, once along the rows
        p = np.pad(points, ((2, 2), (0, 0)), mode="edge")
        before2, before, here, after, after2 = p[:-4], p[1:-3], p[2:-2], p[3:-1], p[4:]
        finer = np.empty((2 * len(points), points.shape[1]), F)
        finer[::2] = -.0234375 * before2 + .2265625 * before + .8671875 * here - .0703125 * after
        finer[1::2] = -.0234375 * after2 + .2265625 * after + .8671875 * here - .0703125 * before
        points = finer.T
    return cut(points)[1]


def side_guess(points, difference, smooth, left_right):
    """Better guess for squares whose 4 neighbours are finished: trust the direction in which the picture changes least."""
    if left_right:  # the same with rows and columns exchanged
        return side_guess(points.T, difference.T, smooth.T, False).T
    # the neighbours have the same difference
    same = (shifted(difference, 0, -1) + shifted(difference, 0, 1)) / 2
    # a straight line between the two nearest halves
    slope = (shifted(points - difference, -1, 0) - shifted(points + difference, 1, 0)) / 6
    change_along = np.abs(shifted(points, 0, -1) - points) + np.abs(shifted(points, 0, 1) - points) + 1
    change_across = np.abs(shifted(points, -1, 0) - points) + np.abs(shifted(points, 1, 0) - points) + 1
    better, inside = smooth.copy(), np.s_[1:-1, 1:-1]
    better[inside] = ((same * change_across + slope * change_along) / (change_along + change_across))[inside]
    return better


def diagonal_guess(difference):
    """The diagonal difference, from the finished differences around the square."""
    tb, lr = difference[0], difference[1]
    return (shifted(tb, 0, -1) - shifted(tb, 0, 1) + shifted(lr, -1, 0) - shifted(lr, 1, 0)) * F(.07421875)


def follow_brightness(bright, correction, colour):
    """Colours usually change where brightness changes: (correction of the brightness) x (how much colour followed
    brightness nearby)."""
    def mean(values):                                                           # of the 3x3 points around
        column = shifted(values, -1, 0) + values + shifted(values, 1, 0)
        return (shifted(column, 0, -1) + column + shifted(column, 0, 1)) / 9
    b, c = mean(bright), mean(colour)
    ratio = (mean(bright * colour) - b * c) / (mean(bright * bright) - b * b + 20)
    return np.clip(ratio, F(-1.5), F(1.5)) * correction


# ==================== 5. store or read what the guesses missed ====================

class Channel:
    """Brightness or one colour, as far as writer and reader both know it."""

    def __init__(self):
        self.points = self.before = np.zeros((1, 1), F)     # the picture so far, and one level earlier
        self.size = np.zeros((3, 1, 1), int)                # sizes of the numbers stored in the last level
        self.empty = np.zeros((1, 1), int)                  # and its empty squares
        self.average, self.truth = None, []                 # writer only: from the way up


class Codec:
    def __init__(self, writing, height, width, q256):
        self.writing, self.height, self.width, self.q = writing, height, width, F(q256 / 256)
        self.levels = max(1, (max(height, width) - 1).bit_length())             # one square covers the whole picture
        self.channel = [Channel() for _ in range(3)]
        self.correction = None  # what the last level added to the smooth guess of brightness
        self.coder = []                                     # one coder for every strip of the present level
        self.worth = None                                   # writer only: WORTH for every 8x8 pixels
        self.learned = [[new_chances(TOP + 1, GROUPS) for _ in range(5)] for _ in range(3)]  # chances after the level before


def halved(size, times):
    return -(-size >> times)


def middle(square, left, size):
    """The pixel in the middle of a square (row or column)."""
    return min(size - 1, (2 * square + 1) << left)


def strips_in(rows):
    return 1 if rows < 2 * STRIP else rows // STRIP


def strip_start(s, strip, rows):
    return rows if strip == len(s.coder) else strip * STRIP


def mark_empty(s, c, level, step, expected):
    """One mark for every 16x16 squares: 1 = nothing is stored here. The writer decides from the smooth guess, before going
    into details."""
    me, (height, width) = s.channel[c], expected.shape[1:]
    empty = np.zeros((halved(height, 4), halved(width, 4)), int)
    before, bright, quiet = enlarged(me.empty, *empty.shape), s.channel[0].empty, None
    for strip, coder in enumerate(s.coder):
        chance = new_chances(24)
        first, last = strip_start(s, strip, height) // SIDE, halved(strip_start(s, strip + 1, height), 4)
        for y in range(first, last):
            for x in range(empty.shape[1]):
                if s.writing:
                    here = np.s_[:, y * SIDE:(y + 1) * SIDE, x * SIDE:(x + 1) * SIDE]
                    quiet = np.abs(me.truth[level][here] - expected[here]).max() < QUIET * step
                left, above = empty[y, x - 1] if x else 0, empty[y - 1, x] if y > first else 0
                around = left + 2 * above + 4 * before[y, x] + (8 + 8 * bright[y, x] if c else 0)
                empty[y, x] = learn(coder, quiet, chance[around])
    return empty


# Where a number belongs: big or small neighbours (NEAR) and big or small numbers in the square around it (far).
LIMIT, WEIGHT = F([.5, 1.2, 2.2, 3.2, 4.7, 6.7, 9.7, 15]), F([1, 1, .6])
NEAR = [[[7 * int((total * WEIGHT[turn] + hint * F(.5) > LIMIT).sum()) for hint in range(32)] for total in range(64)]
        for turn in range(3)]


def surroundings(s, c, j, guess, step, size):
    """far and hint: what is known about every square before looking at finished neighbours."""
    big = enlarged(s.channel[c].size, *guess.shape).astype(F)  # the numbers of the larger square around it
    around = big[j] + F(.3) * (big[0] + big[1] + big[2]) + F(1.5) * np.abs(guess) / step
    if c:
        around = around + F(.7) * s.channel[0].size[j].astype(F)  # colours: the number of the brightness here
    far = sum((around > F(limit)).astype(int) for limit in (.15, .4, .8, 1.4, 2.4, 4.5))
    hint = np.zeros(guess.shape, int)
    for k in range(j):                                                          # the ways that are already finished
        near = [shifted(size[k], down, right, "constant") for down, right in ((-1, 0), (1, 0), (0, -1), (0, 1))]
        hint += 2 * size[k] + sum(near)
    return far, np.minimum(hint, 31)


def neighbours(sizes, y, x, turn, rows):
    """Sizes of the finished neighbours in the same way. rows = finished rows above in this strip (the strip above may not
    be ready). `sizes` has a border of 2."""
    here, up, down = sizes[y + 2], sizes[y + 1], sizes[y + 3]
    x += 2
    corners = up[x - 1] + up[x + 1] if rows else 0
    if turn == 0:
        return corners + 2 * (here[x - 1] + (up[x] if rows else 0))
    if turn == 1:
        return 2 * corners + here[x - 2] + (sizes[y][x] if rows > 1 else 0)
    return corners + 2 * (here[x - 1] + here[x + 1] + up[x] + down[x])


def correct_strip(s, c, level, j, turn, wanted, numbers, sizes, far, hint, empty, strip):
    """Store or read the numbers of one way (j) in one strip. turn 0: all squares; turn 1, then 2: the black and the white
    squares of a chessboard."""
    left, (height, width) = s.levels - 1 - level, numbers.shape
    first, last = strip_start(s, strip, height), strip_start(s, strip + 1, height)
    tall = height if j == 1 else halved(s.height, left) // 2  # squares with two halves inside the picture
    wide = width if j == 0 else halved(s.width, left) // 2
    coder, before = s.coder[strip], s.learned[c][j + 3 if turn == 2 else j]
    chance = [[[yes, min(CARRY, seen)] for yes, seen in groups] for groups in before]
    for y in range(first, min(tall, last)):
        for x in range((y + turn + 1) % 2 if turn else 0, wide, 2 if turn else 1):
            if empty[y // SIDE][x // SIDE]:                                     # the guess is good enough
                continue
            group = NEAR[turn][min(63, neighbours(sizes, y, x, turn, y - first))][hint[y][x]] + far[y][x]
            number = 0
            if s.writing:
                worth = s.worth[middle(y, left, s.height) // 8][middle(x, left, s.width) // 8]
                number = choose(wanted[y][x], chance, group, worth)
            number = code_number(coder, number, chance, group)
            sizes[y + 2][x + 2] = min(255, abs(number))
            numbers[y, x] = number
    return chance


def correct(s, c, level, j, turn, step, guess, result, size, empty):
    """Correct the guessed differences of one way (j); fills result[j] and size[j]."""
    far, hint = (values.tolist() for values in surroundings(s, c, j, guess, step, size))
    wanted = ((s.channel[c].truth[level][j] - guess) / step).tolist() if s.writing else None
    numbers, sizes = np.zeros(guess.shape, int), np.pad(size[j], 2).tolist()  # Python lists are faster than numpy here
    chances = [correct_strip(s, c, level, j, turn, wanted, numbers, sizes, far, hint, empty.tolist(), strip)
               for strip in range(len(s.coder))]
    s.learned[c][j + 3 if turn == 2 else j] = chances[len(chances) // 2]
    size[j] = np.array(sizes)[2:-2, 2:-2]
    corrected = np.where(numbers == 0, guess, guess + (numbers.astype(F) - np.sign(numbers).astype(F) * PULL) * step)
    # squares of this turn that are inside the picture; the other differences stay 0
    left, (height, width) = s.levels - 1 - level, guess.shape
    now = np.add.outer(np.arange(height), np.arange(width)) % 2 == turn - 1 if turn else np.ones(guess.shape, bool)
    if j != 1:
        now[halved(s.height, left) // 2:] = False
    if j != 0:
        now[:, halved(s.width, left) // 2:] = False
    result[j][now] = corrected[now]


# ==================== 6. the way down: from one square to single pixels ====================

def refine(s, c, level):
    """Cut every square of one channel in four."""
    me, points = s.channel[c], s.channel[c].points
    left = s.levels - 1 - level                                                 # levels still to come
    step = s.q / F(1 << left) * (COLOUR_STEP if c else F(1))                    # big squares are stored more exactly
    step = step * (SMALLEST if left == 0 else np.sqrt(SMALLEST) if left == 1 else F(1))
    size, result = np.zeros((3, *points.shape), int), np.zeros((3, *points.shape), F)
    expected = guess(points)
    if c:
        expected = expected + follow_brightness(s.channel[0].before, s.correction, points)
    empty = mark_empty(s, c, level, step, expected)
    if c == 0:                                                                  # brightness: half of the squares first,
        for j in range(2):                                                      # then better guesses for the rest
            correct(s, c, level, j, 1, step, expected[j], result, size, empty)
            better = side_guess(points, result[j], expected[j], j == 1)
            correct(s, c, level, j, 2, step, better, result, size, empty)
        correct(s, c, level, 2, 0, step, diagonal_guess(result), result, size, empty)
        s.correction = result - expected
    else:
        for j in range(3):
            correct(s, c, level, j, 0, step, expected[j], result, size, empty)
    me.size, me.empty, me.before = size, empty, points
    me.points = join(points, result, halved(s.height, left), halved(s.width, left))


def open_level(s, strips, file):
    """Every level is stored apart: the number of bytes of each strip, then the strips. So a small picture needs only the
    start of the file."""
    if s.writing:
        s.coder = [Coder() for _ in range(strips)]
        return
    sizes = []
    for _ in range(strips):
        size, shift, more = 0, 0, True
        while more and shift < 35:
            byte = file.pop(0) if file else 0
            size, shift, more = size | (byte & 127) << shift, shift + 7, byte > 127
        sizes.append(size)
    s.coder = []
    for size in sizes:
        s.coder.append(Coder(bytes(file[:size])))
        del file[:size]


def close_level(s, file):
    if not s.writing:
        return
    # one more byte settles the range; the reader continues with zeros by itself
    done = [bytes(coder.bytes + bytes([(coder.low >> 24) + 1 & 255])).rstrip(b"\0") for coder in s.coder]
    for n in map(len, done):
        while n > 127:
            file.append(n & 127 | 128)
            n >>= 7
        file.append(n)
    file += b"".join(done)


def rebuild(s, levels, file):
    """Writer: adds to `file`. Reader: takes from it. Both end with the same picture in channel[..].points."""
    for level in range(max(1, levels)):
        open_level(s, strips_in(len(s.channel[0].points)), file)
        if level == 0:  # start: one average for the whole picture
            for me in s.channel:
                start, value = round(float(me.average[0, 0])) + 128 if s.writing else 0, 0
                for i in reversed(range(9)):
                    value = value << 1 | code(s.coder[0], start >> i & 1, 32768)
                me.points = np.full((1, 1), value - 128, F)
        if level < levels:
            for c in range(3):
                refine(s, c, level)
        close_level(s, file)


# ==================== 7. optional last step: a promise for every pixel ====================

def repair(s, most, truth, shown, file):
    """Store what is still wrong in the finished picture, so that no pixel value is off by more than `most`. most = 0: an
    exact copy."""
    height, width, step = s.height, s.width, 2 * most + 1
    far = np.minimum(enlarged(s.channel[0].size, height, width).sum(0), 6).tolist()
    if s.writing:
        miss = truth.astype(int) - shown
        wanted = (np.sign(miss) * ((np.abs(miss) + most) // step)).tolist()
    numbers = np.zeros((height, width, 3), int)
    open_level(s, strips_in(height), file)
    for strip, coder in enumerate(s.coder):
        chance, up = [new_chances(TOP + 1, GROUPS) for _ in range(3)], [[0] * (width + 2) for _ in range(3)]
        for y in range(strip_start(s, strip, height), strip_start(s, strip + 1, height)):
            here = [[0] * (width + 2) for _ in range(3)]                        # sizes, with a border of 1
            for x in range(width):
                green = 0
                for k, i in enumerate((1, 0, 2)):  # green first; red and blue are stored as
                    number = wanted[y][x][i] - green if s.writing else 0        # a difference to it
                    near = 2 * here[k][x] + 2 * up[k][x + 1] + up[k][x] + up[k][x + 2]
                    group = NEAR[0][min(63, near)][min(31, 2 * abs(green) if k else 0)] + far[y][x]
                    number = code_number(coder, number, chance[k], group)
                    here[k][x + 1] = min(255, abs(number))
                    numbers[y, x, i] = number = number + green
                    if k == 0:
                        green = number
            up = here
    close_level(s, file)
    return np.clip(shown + numbers * step, 0, 255).astype(np.uint8)


# ==================== 8. contrast ====================

def measure_contrast(bright):
    """Writer: mistakes are easy to see in calm places and hidden in busy ones. Contrast = standard deviation in 8x8 pixels.
    Returns the price of a bit for every 8x8 pixels."""
    height, width = bright.shape
    down, right = -height % 8, -width % 8
    values = np.pad(bright, ((0, down), (0, right)))                            # 0 outside the picture changes no sum
    inside = np.pad(np.ones(bright.shape, F), ((0, down), (0, right)))
    total, squares, count = (np.zeros((halved(height, 3), halved(width, 3)), F) for _ in range(3))
    for y in range(8):
        for x in range(8):                                                      # one pixel of every 8x8 at a time
            v = values[y::8, x::8]
            total, squares, count = total + v, squares + v * v, count + inside[y::8, x::8]
    spread = squares / count - total / count * (total / count)
    return (WORTH * (1 + np.sqrt(np.maximum(spread, 0)) / CONTRAST)).tolist()


# ==================== 9. pictures <-> files ====================

def to_planes(rgb):
    """Brightness and two colours, as in JPEG."""
    r, g, b = np.moveaxis(rgb.astype(F), -1, 0)
    return (.299 * r + .587 * g + .114 * b, -.168736 * r - .331264 * g + .5 * b, .5 * r - .418688 * g - .081312 * b)


def to_picture(s):
    b, u, v = (me.points for me in s.channel)
    rgb = np.stack([b + 1.402 * v, b - .344136 * u - .714136 * v, b + 1.772 * u], -1)
    return np.rint(np.clip(rgb, 0, 255)).astype(np.uint8)


def encode(rgb, q=6.5, most=-1):
    """rgb: uint8 array of height x width x 3. q: rounding step of the smallest squares, smaller = better.
    most: largest allowed error of any pixel value, 0 = exact copy, -1 = no promise.
    Returns the file, and the picture the reader will see."""
    if rgb.dtype != np.uint8 or rgb.ndim != 3 or rgb.shape[2] != 3:
        raise ValueError("needs a uint8 array of height x width x 3")
    height, width, q256 = *rgb.shape[:2], round(q * 256)
    if not (1 <= height <= 65535 and 1 <= width <= 65535 and 64 <= q256 <= 65535 and -1 <= most <= 100):
        raise ValueError("sides must be 1 to 65535, q 0.25 to 255, most -1 to 100")
    s = Codec(True, height, width, q256)
    file = bytearray(struct.pack(HEAD, b"3", height, width, q256, most + 1))

    planes = to_planes(rgb)
    s.worth = measure_contrast(planes[0])
    for me, plane in zip(s.channel, planes):
        me.average = plane
        for _ in range(s.levels):                                               # bottom up
            me.average, difference = cut(me.average)
            me.truth.insert(0, difference)
    rebuild(s, s.levels, file)                                                  # top down

    shown = to_picture(s)
    if most >= 0:
        shown = repair(s, most, rgb, shown, file)
    return bytes(file), shown


def decode(data, halvings=0):
    """The picture in this file. halvings = 1: half the width and height, 2: a quarter, ... (needs only the start)."""
    start = struct.calcsize(HEAD)
    if len(data) < start or data[:1] != b"3" or halvings < 0:
        raise ValueError("not a .sqg file of version 2.3")
    _, height, width, q256, promise = struct.unpack(HEAD, data[:start])
    if not height or not width or q256 < 64 or promise > 101:
        raise ValueError("not a .sqg file of version 2.3")
    s, file = Codec(False, height, width, q256), bytearray(data[start:])
    rebuild(s, s.levels - halvings, file)                                       # top down
    shown = to_picture(s)
    return repair(s, promise - 1, None, shown, file) if promise and not halvings else shown


def main(encode=encode, decode=decode):
    p = argparse.ArgumentParser()
    p.add_argument("command", choices=("encode", "decode"))
    p.add_argument("source", type=Path)
    p.add_argument("target", type=Path)
    p.add_argument("--q", type=float, default=6.5, help="smaller = better quality, larger file")
    p.add_argument("--most", type=int, default=-1, help="no pixel value may be off by more than this; 0 = exact copy")
    p.add_argument("--halvings", type=int, default=0, help="1 = half the width and height, 2 = a quarter, ...")
    a = p.parse_args()
    if a.command == "encode":
        data, _ = encode(np.asarray(Image.open(a.source).convert("RGB")), a.q, a.most)
        a.target.write_bytes(data)
        print(f"{len(data) / 1024:.2f} KB")
    else:
        Image.fromarray(decode(a.source.read_bytes(), a.halvings)).save(a.target)


if __name__ == "__main__":
    main()
