# Blocks and guessing

A small image compressor. It cuts a photo into smaller and smaller squares, **guesses every cut before looking, and stores only the
mistakes**. Fixed formulas, no AI, nothing trained.

![The same photo at the same file size: JPEG on the left, this compressor on the right](images/v2/same_size.png)

*The same photo at about the same file size (8.7 and 8.5 KB). Both are squeezed far too hard, to make the difference easy to see.*

This is an experiment, not a replacement for the formats you use. At the same SSIMULACRA2 score its files are smaller than those of
JPEG (Pillow), WebP and JPEG 2000. AVIF and JPEG XL still do better on most photos, and opening a photo at full size is slow.
See [the results](#results).

New to the idea? [Read the illustrated article](https://medium.com/@eran-str/can-you-beat-jpeg-by-cutting-a-photo-into-squares-30ddc5129981)
(written for version 1, with an update on version 2).

## Download: Windows, Mac and Linux

```bash
pip install blocks-and-guessing
```

This installs the compiled version for your system from [PyPI](https://pypi.org/project/blocks-and-guessing/). No compiler needed.
Packages to download by hand, and programs that work without Python, are in [`compiled/`](compiled):

| System | For Python (`pip install`) | Without Python (`.ppm` pictures only) |
|---|---|---|
| **Windows, 64-bit** | [Python package](compiled/blocks_and_guessing-2.3.0-py3-none-win_amd64.whl) | [program](compiled/squares-windows-x86_64.exe) |
| **Mac, Apple chip** | [Python package](compiled/blocks_and_guessing-2.3.0-py3-none-macosx_11_0_arm64.whl) | [program](compiled/squares-mac-arm64) |
| **Mac, Intel** | [Python package](compiled/blocks_and_guessing-2.3.0-py3-none-macosx_11_0_x86_64.whl) | [program](compiled/squares-mac-x86_64) |
| **Linux, 64-bit Intel or AMD** | [Python package](compiled/blocks_and_guessing-2.3.0-py3-none-manylinux2014_x86_64.manylinux_2_17_x86_64.manylinux_2_28_x86_64.whl) | [program](compiled/squares-linux-x86_64) |

The install command for each system is under [Install](#install). For normal photos (PNG, JPEG, ...) use the Python package.

**This repository is at version 2.3; PyPI still has version 2.0.0.** For 2.3, take a package from the table, or
`pip install git+https://github.com/eran-str/blocks-and-guessing` (needs `gcc`).

| Version | What changed | Opens files of |
|---|---|---|
| **2.3** | the writer puts more of the mistakes into busy places, where they are hard to see; one rounding setting less | 2.3 only |
| 2.0 | new code, exact copies, several cores (commit `37f9bac`) | 2.0 only |
| 1 | the first version (commit `768ecac`) | 1 only |

## How it works

### 1. Cut

Start with one square that covers the whole photo and holds its average colour. Cut it into four. Three numbers describe the cut:

![Top against bottom, left against right, one diagonal against the other](images/three_questions.png)

Three are enough for four quarters, because the average of the whole square is known from the previous step and has to be preserved.
Repeat inside every quarter until the squares are single pixels.

The averages and differences themselves are an old idea (Haar, 1909). Everything below is about storing fewer of them.

### 2. Guess

Take four neighbouring squares with averages 100, 100, 200 and 200, and cut the second one in half. It sits next to something bright,
so its right half is probably brighter. A smooth curve through the averages suggests 86 and 114.

![Flat blocks need a correction of 12, the smooth guess only about 2](images/guess.png)

If the real values are 88 and 112, only an error of about 2 has to be stored instead of 12. The reader makes exactly the same guess, so
the guess takes no space.

The guesses get better as more of the picture is finished:

- **Brightness, smaller squares:** half of the squares are done first, like the black fields of a chessboard. The other half can then use
  finished neighbours on all four sides, and trusts the direction in which the picture changes least.
- **Diagonal:** guessed from the finished top/bottom and left/right differences around it.
- **Colour:** if colour followed brightness in the points around, assume that it still does.

#### A guess is a filter

The smooth guess is a small **filter**, like the ones that find edges in a photo. It slides over the averages of the squares (the pictures
call them blocks), multiplies the 5x5 averages around a square by fixed weights and adds them up. The result is the guess. Only the
difference between the guess and the truth has to be saved:

```
guess             = sum of (weight x neighbouring average)
saved in the file = true difference - guess, rounded
```

![The two 5x5 filters with all their weights, and an example: guess 22.4, true value 20.5, so only -1.9 is stored](images/v2/guess_filter.png)

In the example, the squares above are bright and those below are dark, so the filter expects the top half to be brighter, by 22.4. The true
value is 20.5. At the default quality the step here is 1.6: without a guess the number 13 would be stored, with it only -1. ("Difference"
always means half the gap between the two halves.)

An edge filter stops at its result. Here the result is corrected afterwards, so **a bad guess does not harm the picture, it only costs
bytes**. The same weights are used for every size of square.

**Why are some weights 0?** A square directly above lies equally over the left and the right half, so it says nothing about left against
right. It counts fully in the other filter, top against bottom. The corners do count, but hardly: they are two squares away in both directions.

#### Where the weights come from

They are calculated, not learned. Put every average as a point in the middle of its square and draw a standard smooth curve through the
points (a Catmull-Rom curve, also known as bicubic enlargement). Then read the curve in the middle of each half:

![A smooth curve through the averages 100, 100, 200, 200, read at 93 in the left half and 120 in the right half](images/v2/guess_curve.png)

1. **The curve** passes through every average, and its slope there is (next average - previous average) / 2. That fixes it completely.
2. **The middle of the left half** lies 3/4 of the way from the previous average to this one. Putting 3/4 into the formula of the curve gives
   four weights: `-3, 29, 111, -9`, all divided by 128.
3. **The right half** is the mirror image: `-9, 111, 29, -3`.
4. **Half the gap** between the two: `-1.5, 19, 0, -19, 1.5`, divided by 128. The middle square cancels out.
5. **The other direction** is the average of the two halves: `-1.5, 10, 111, 10, -1.5`, divided by 128. Every weight of the 5x5 filter is one
   number from step 4 times one from step 5. The largest is 19/128 x 111/128 = 0.129.

*Check with the curve above:* (19 x (100 - 200) - 1.5 x (100 - 200)) / 128 = -13.7. The left half is guessed 13.7 darker than the average of 100
and the right half 13.7 brighter: 86 and 114, as before.

#### The other three guesses

They start from the same idea but use more of what is already finished. These squares were picked because they show the effect well:

![Real examples of the chessboard, diagonal and colour guesses next to the smooth guess and the true value](images/v2/guess_others.png)

| Guess | Why it is needed | Kind of filter | Where its numbers come from |
|---|---|---|---|
| **Smooth** | brightness mostly changes gradually | fixed | the curve above |
| **Chessboard** | a smooth curve blurs sharp edges; finished neighbours show where the edge is | adapts to the direction of the edge | the nearest halves of the two neighbours are 1.5 squares apart, which gives the 1/6 of the straight line |
| **Diagonal** | the smooth guess says almost nothing about slanted edges | fixed, over finished differences | 19/128 from step 4, halved because two estimates are averaged: 19/256 |
| **Colour** | colour often changes where brightness does | adapts: the ratio is worked out again at every place | the 3x3 averages around; the limits 20 and 1.5 were set by hand |

The exact formulas are [below](#the-method-in-formulas), and [this table](#how-much-does-the-guessing-save) shows how much each guess saves. The
colour guess has a weak spot: for the very smallest squares it makes the guess slightly worse on CLIC photos and much worse on Kodak photos.

#### Is it symmetry, or were the weights fitted to photos?

**Mostly symmetry, and a standard curve. No weight was fitted to a group of photos.**

- **Symmetry** fixes the pattern: left and right are mirror images with opposite signs, the middle is 0, and top/bottom is the same filter turned by 90°.
- **The curve** fixes the sizes of the weights.
- **Photos were used only to choose between ideas**, such as flat, straight line or smooth curve, and for the few settings listed under
  [different kinds of pictures](#different-kinds-of-pictures-and-a-second-measure).

### 3. Store the mistakes

Each mistake is divided by a step and rounded. The setting `q` decides the step. Larger squares get finer steps, because an error there
covers more pixels, and the two smallest sizes get a little coarser ones, because the eye notices mistakes there least. Most numbers
become 0.

![Where numbers have to be stored, in white, for three methods](images/black_white.png)

*White = something has to be stored. Guessing turns most of the blurry background black. (Drawn with version 1.)*

An arithmetic coder writes the numbers. It looks at the finished numbers nearby to estimate how likely a zero is, so an expected zero costs
much less than one bit. Areas of 16x16 squares without any correction get a single mark and are skipped. The writer also replaces a number
by a smaller one when that saves more bytes than it costs in quality. In busy places, such as grass or hair, it does so more readily than
in calm ones, such as sky or skin, because mistakes are harder to see there.

### 4. One file, many sizes

The file is sorted from large squares to small ones, so its beginning is already a complete small picture.

![A lighthouse appearing step by step while more of one file is read](images/v2/growing.png)

**Example: what is saved in every level.** Level 1 cuts one big square, level 10 cuts squares of 2x2 into single pixels:

![For every level: the picture so far, where numbers are saved, number and size of the squares, and how many numbers are saved](images/v2/levels.png)

<details>
<summary>The same as a table, with the bytes of every level</summary>

| Level | Squares to cut | Size of a square, pixels | Numbers in this level | Share of all numbers | Numbers saved (not 0) | Share that is saved | Bytes in the file |
|---|---|---|---|---|---|---|---|
| 1 | 1 x 1 = 1 | 1024 x 1024 | 3 | 0.000% | 3 | 100.0% | 24 |
| 2 | 2 x 1 = 2 | 512 x 512 | 12 | 0.001% | 12 | 100.0% | 39 |
| 3 | 3 x 2 = 6 | 256 x 256 | 54 | 0.005% | 54 | 100.0% | 76 |
| 4 | 6 x 4 = 24 | 128 x 128 | 216 | 0.02% | 206 | 95.4% | 196 |
| 5 | 12 x 8 = 96 | 64 x 64 | 864 | 0.07% | 703 | 81.4% | 559 |
| 6 | 24 x 16 = 384 | 32 x 32 | 3,456 | 0.3% | 1,934 | 56.0% | 1,388 |
| 7 | 48 x 32 = 1,536 | 16 x 16 | 13,824 | 1.2% | 4,657 | 33.7% | 3,088 |
| 8 | 96 x 64 = 6,144 | 8 x 8 | 55,296 | 4.7% | 10,577 | 19.1% | 6,445 |
| 9 | 192 x 128 = 24,576 | 4 x 4 | 221,184 | 18.8% | 25,224 | 11.4% | 13,816 |
| 10 | 384 x 256 = 98,304 | 2 x 2 | 884,736 | 75.0% | 41,691 | 4.7% | 21,943 |
| **all** | **131,073** | | **1,179,645** | **100%** | **85,061** | **7.2%** | **47,574** |

</details>

The last level holds 75% of all numbers, but the guesses are good enough that only 4.7% of them have to be saved.

### 5. If you want: a promise for every pixel

With `--most 2`, no pixel value is off by more than 2: a last step stores what is still too far away. `--most 0` gives an exact copy.

## The code

| Way | How often | What happens |
|---|---|---|
| up, writer only | once | `cut`: pixels -> averages of 2x2 -> of 4x4 -> ... -> one square |
| down, writer | once | `rebuild`: guess, store the mistakes, `join` |
| down, reader | once | `rebuild`: guess, read the mistakes, `join` |

The writer has to walk down like the reader, because both must guess from the same, slightly wrong picture.

`squares.py` and `squares.c` have the same functions in the same order and write exactly the same files. Start with
[`squares.py`](blocks_and_guessing/squares.py).

**Written to be read.** The code is meant to be clear and simple first. There is no hand-written assembler and there are no special
instructions for one kind of processor or for graphics cards; the compiler does what it can by itself. The few settings are round values
picked by hand, not fine-tuned. The formats compared below have had years of such work. So the times here show what a simple program does,
not the limit of the method.

## The method in formulas

Everything in one line:

```
stored number = round( (true difference - guessed difference) / step )
```

**1. Colours.** Red, green and blue become brightness Y and two colours U and V, with the formulas of JPEG. Most of what we see is in Y,
so U and V can be stored more roughly. The three are then handled one after the other, brightness first.

```
Y =  0.299 R + 0.587 G + 0.114 B
U = -0.169 R - 0.331 G + 0.5   B
V =  0.5   R - 0.419 G - 0.081 B
```

**2. Cut.** Four neighbours `A B` (top) and `C D` (bottom) become one average and three differences. The same is done again with the
averages, until one number is left. Nothing is lost: the four values come back exactly (apart from the rounding of the computer).

```
m = (A + B + C + D) / 4      average               A = m + t + s + d
t = (A + B - C - D) / 4      top - bottom          B = m + t - s - d
s = (A - B + C - D) / 4      left - right          C = m - t + s - d
d = (A - B - C + D) / 4      one diagonal - other  D = m - t - s + d
```

*Example:* 10, 12, 20, 22 give m = 16, t = -5, s = -1, d = 0. In smooth places the differences are small, and small numbers are cheap.

**3. Guess.** The reader goes from large squares to small ones, so it already knows the averages `m` of the whole level. From these it
guesses t, s and d. The writer makes the same guess, so nothing has to be stored for it.

```
smooth curve, left half of square i (the right half is the mirror image, top and bottom work the same):
    a = (-3 m[i-2] + 29 m[i-1] + 111 m[i] - 9 m[i+1]) / 128

brightness, second half of the chessboard:
    g = (N c2 + S c1) / (c1 + c2)
    N = average difference of the two neighbours along the cut
    S = the difference that a straight line between the two neighbours across the cut would give
    c1, c2 = how much the averages change along and across the cut, plus 1

brightness, diagonal:
    g = 19/256 (t[left] - t[right] + s[above] - s[below])

colours:
    g = smooth guess + p (rebuilt Y difference - smooth guess of Y)
    p = cov(Y, colour) / (var(Y) + 20) in the 3x3 averages around, kept between -1.5 and 1.5
```

If the picture hardly changes along the cut, c1 is small and the guess trusts N; if it hardly changes across, it trusts S. The "plus 1"
and the "20" only keep very flat places calm.

**4. Rounding step.** `k` is the number of levels still to come and `q` the quality setting. One mistake in a large square covers many
pixels, so every larger size gets half the step of the size before.

```
step = q / 2^k * colour * size
colour = 1 for brightness, 1.5 for U and V
size   = 1.45 for the smallest squares, sqrt(1.45) = 1.20 for the next size, 1 for all others
```

**5. The writer chooses the number.** The nearest number is not always the best one: a smaller number costs fewer bits. The writer takes
the `n` with the lowest price.

```
r     = |true difference - guess| / step
price = (r - v)^2 + w * bits(n)          v = 0 for n = 0, otherwise n - 0.0525
w     = 0.02 (1 + contrast / 10)         contrast = standard deviation of Y in the 8x8 pixels there
```

A larger `w` means that saving bits matters more. It grows with the contrast, so mistakes go to busy places.

**6. The reader rebuilds the difference.**

```
difference = guess + sign(n) (|n| - 0.0525) step         or just the guess, if n = 0
```

Small mistakes are more common than large ones, so the true value lies a little closer to 0 than the middle of the rounding step. That is
what the 0.0525 is for.

*Example:* the true t is -5, the guess is -2.4 and the step is 2. Then (-5 + 2.4) / 2 = -1.3, so -1 is stored. The reader gets
-2.4 - 0.9475 * 2 = -4.3.

**7. Packing.** Every number becomes yes/no questions: more than 0? more than 1? ... An answer with chance `p` costs -log2(p) bits, and the
chance learns from every answer. There are separate chances for 63 kinds of surroundings.

```
p <- p + (answer - p) / (seen + 1.5)          answer = 1 or 0, seen = answers so far, at most 127
```

### Which formats do something similar?

🟢 close  🟡 partly  🔴 different

| Step | JPEG | JPEG 2000 | WebP (lossy) | AVIF | JPEG XL |
|---|---|---|---|---|---|
| **1. Colours** | 🟢 same formulas | 🟢 same formulas | 🟢 similar, colours at half size | 🟢 similar, often at half size | 🔴 own colours, modelled on the eye |
| **2. Cut** | 🔴 waves in 8x8 pixels | 🟢 also halves again and again, with longer filters | 🔴 waves in 4x4 pixels | 🔴 waves, many block sizes | 🟡 mostly waves; its "squeeze" mode is close |
| **3. Guess** | 🔴 only the average of a block | 🟡 smooth, built into the filter | 🟡 from finished pixels beside the block | 🟡 the same with many directions; colour from brightness | 🟡 colour from brightness; smooth guess in "squeeze" |
| **4. Rounding step** | 🟡 a table for every wave | 🟢 a step for every level | 🟡 a few steps | 🟡 a step and optional tables | 🟡 tables, also different from place to place |
| **5. Bits against error** | 🟡 only some writers (mozjpeg) | 🟡 leaves out the least useful bits | 🟢 at its slower settings | 🟢 yes | 🟡 a simpler way |
| **6. Pull towards 0** | 🔴 usually not | 🟡 the reader may; OpenJPEG takes the middle | 🔴 no | 🔴 no | 🟢 similar |
| **7. Packing** | 🔴 usually fixed code tables | 🟢 yes/no answers, chances that learn | 🟡 yes/no answers, chances set per picture | 🟡 chances learn, up to 16 answers per question | 🟡 chances are stored in the file |

JPEG 2000 is the closest relative. This table is my own summary from the published descriptions and the source code of the formats; please
tell me if a cell is wrong.

**Where this method differs** is mostly step 3:

- **The chessboard.** Half of the squares are stored first; the other half is then guessed from finished neighbours on all four sides.
- **The diagonal** is guessed from the finished top/bottom and left/right differences around it.
- **Colour follows brightness without any extra data.** AVIF and JPEG XL store how strongly; here the reader works it out from what it has.
- **One rule for every size**, from the whole photo down to single pixels. There are no blocks, modes or directions to choose and store.

Each part has relatives in [earlier work](#earlier-work). What is new is at most the combination.

## Use it

Blocks + guessing files end in **`.sqg`** (square + guess), because `.bkg` is already taken by other programs.

### Install

```bash
pip install blocks-and-guessing
```

It needs Python 3.10 or newer. There are ready-made packages with the C code inside for Windows (64-bit), Mac (Apple chip and Intel) and
Linux (64-bit Intel or AMD). On other systems pip compiles the C code itself, which needs `gcc`.

The newest code, straight from this repository (needs `gcc`): `pip install git+https://github.com/eran-str/blocks-and-guessing`

Each package was built on its own system by [GitHub Actions](.github/workflows/build.yml) and passed the test there: all four write exactly the same
files. On a Mac it uses one core, elsewhere up to four.

### In Python

```python
import numpy as np
from PIL import Image
import blocks_and_guessing as bg

picture = np.asarray(Image.open("photo.png").convert("RGB"))
data, shown = bg.encode(picture, q=6.5)          # the file as bytes, and the picture that the reader will see
exact, _ = bg.encode(picture, q=2.5, most=0)     # an exact copy

back = bg.decode(data)
small = bg.decode(data, halvings=1)              # half the width and height, reads only part of the file
```

### On the command line

```bash
sqg encode photo.png photo.sqg                   # --q 6.5 is the default; smaller = better quality, larger file
sqg encode photo.png exact.sqg --q 2.5 --most 0  # an exact copy (it is smallest at about q 2.5)
sqg decode photo.sqg back.png
sqg decode photo.sqg small.png --halvings 1      # half the width and height; 2 = a quarter, ...
```

`python blocks_and_guessing/squares.py` takes the same commands, but needs seconds instead of milliseconds.

| `--q` | 12.6 | 9.6 | **6.8** | 4.2 | 2.9 |
|---|---|---|---|---|---|
| average SSIMULACRA2 score, 24 Kodak photos | 50 | 60 | **70** | 80 | 85 |

### Without Python

`compiled/` also has small programs for the same four systems. They read and write only `.ppm` pictures. They are not signed, so Windows and
Mac may warn before the first start. To compile it yourself:

```bash
gcc -O3 -march=native -ffp-contract=off -fno-trapping-math -fopenmp -DPROGRAM blocks_and_guessing/squares.c -o squares -lm
./squares encode photo.ppm photo.sqg 6.5
./squares decode photo.sqg back.ppm
```

### Files

| File | What it is |
|---|---|
| [`blocks_and_guessing/squares.py`](blocks_and_guessing/squares.py) | **start here to read:** the whole method in Python |
| [`blocks_and_guessing/squares.c`](blocks_and_guessing/squares.c) | the same method in C, to use |
| [`blocks_and_guessing/squares_fast.py`](blocks_and_guessing/squares_fast.py) | runs the C code from Python |
| [`tests/test_squares.py`](tests/test_squares.py) | checks that both write the same files, on every system |
| [`compiled/`](compiled) | packages and programs for Windows, Mac and Linux |

## Results

In every table and chart, minus means that version 2 is **smaller**. JPEG is the default writer of Pillow, libjpeg-turbo.
Many programs and libraries use it by default, so it is the JPEG you usually get. Newer writers make smaller JPEG files: see
[better JPEG writers](#better-jpeg-writers).

**The tables and charts were made with version 2.0, except where they say 2.3, as the scoreboard below does.** The difference is small:

| Size of version 2.3 against | Equal SSIMULACRA2 of 70 | Equal SSIM of 0.94 | Equal error (RMSE 4) |
|---|---|---|---|
| **version 2.0** | **-2%** | **-3%** | **+2%** |
| JPEG | -25% | -29% | -38% |
| JPEG 2000 | -22% | -9% | +5% |
| WebP | -15% | 0% | -5% |
| JPEG XL | +2% | -3% | -14% |
| AVIF | +12% | +21% | +11% |

24 Kodak photos. On 14 larger CLIC photos (the middle 768x768 pixels) the change against 2.0 is about the same: -2%, -2% and +2%.

### Close to the true pixels, or pleasant to the eye?

![Four charts with seven dots each: distance to the true pixels against the SSIMULACRA2 score (top) and against ColorVideoVDP (bottom), at two file sizes](images/v2/dots.png)

Every dot is one format, all at the same file size. Left is closer to the true pixels, up is a better score.

- **Top row, SSIMULACRA2:** a score fitted to the opinions of many people. JPEG 2000 is close to the pixels but scores low; JPEG XL is the other way round.
- **Bottom row, [ColorVideoVDP](https://github.com/gfxdisp/ColorVideoVDP):** a model of the human eye that knows the size of the screen and how far away you sit.
  10 means that no difference can be seen.

AVIF is best on all of them. Version 2.3 is better than 2.0 on both scores, but slightly further from the true pixels. **The two scores do not agree
about JPEG:** SSIMULACRA2 puts it far below version 2.3, while ColorVideoVDP puts it slightly above at 58 KB and slightly below at 29 KB.
So a single score does not settle which picture looks better.

### Normal use: photos at the same visible quality

24 Kodak photos (768x512), one processor core, every format at about the same **SSIMULACRA2** score, which is fitted to what people see:

![File size, saving and opening times of seven image formats](images/v2/scoreboard.png)

The same photo in six formats, at most 14 KB each:

![A lighthouse in six formats at about 14 KB](images/v2/formats.png)

### Quality at the same compression ratio

Every format was set, photo by photo, to the same ratio of raw pixels (3 bytes each) to file size. 20:1 is about 58 KB per photo here.

![Quality of six formats at ratios from 10:1 to 100:1](images/v2/ratios.png)

Average SSIMULACRA2 score, 24 Kodak photos, higher is better:

| Ratio | KB per photo | **Version 2** | JPEG | JPEG 2000 | WebP | JPEG XL | AVIF | version 1 |
|---|---|---|---|---|---|---|---|---|
| 10:1 | 115 | **88.5** | 84.1 | 86.1 | 85.6 | 88.6 | 87.2 | 86.9 |
| 20:1 | 58 | **76.5** | 70.7 | 70.7 | 72.9 | 77.3 | 78.0 | 72.4 |
| 30:1 | 38 | **66.1** | 57.8 | 58.2 | 61.4 | 67.7 | 69.6 | 60.3 |
| 50:1 | 23 | **49.7** | 32.7 | 38.9 | 43.2 | 48.9 | 55.4 | 41.5 |
| 80:1 | 14 | **31.5** | -0.4 | 18.8 | 22.9 | 23.4 | 38.9 | 22.1 |
| 100:1 | 12 | **22.1** | -17.9 | 9.3 | 12.7 | * | 30.1 | 12.4 |

\* With the tool used, JPEG XL could not make 2 of the 24 photos that small.

- Version 2 beats JPEG, JPEG 2000 and WebP on every photo at every ratio. AVIF is better on average from 20:1 on, JPEG XL slightly better at 20:1 and 30:1.
- **By SSIM the picture is different:** WebP is about equal to version 2 up to 50:1, and AVIF is better at every ratio.

<details>
<summary>The same table with SSIM of the brightness</summary>

| Ratio | **Version 2** | JPEG | JPEG 2000 | WebP | JPEG XL | AVIF | version 1 |
|---|---|---|---|---|---|---|---|
| 10:1 | **0.985** | 0.973 | 0.983 | 0.986 | 0.987 | 0.989 | 0.986 |
| 20:1 | **0.953** | 0.934 | 0.947 | 0.955 | 0.954 | 0.962 | 0.953 |
| 30:1 | **0.924** | 0.903 | 0.916 | 0.925 | 0.923 | 0.939 | 0.923 |
| 50:1 | **0.876** | 0.853 | 0.865 | 0.876 | 0.864 | 0.899 | 0.874 |
| 80:1 | **0.826** | 0.794 | 0.813 | 0.819 | 0.797 | 0.853 | 0.821 |
| 100:1 | **0.802** | 0.761 | 0.789 | 0.791 | * | 0.828 | 0.795 |

</details>

One photo at three ratios (part of the picture):

![A parrot at 20:1, 50:1 and 100:1 in five formats](images/v2/ratios_example.png)

Exact copies of the same 24 photos: version 2 reaches 2.1:1, PNG 1.8:1, WebP 2.5:1, JPEG XL 2.8:1.

### Exact copies: nothing is lost

![File sizes of exact copies for photos, larger photos and text](images/v2/exact.png)

| 24 Kodak photos, exact copies | Size | Against PNG | Save | Open |
|---|---|---|---|---|
| **Version 2, 1 core** | **541 KB** | **-17%** | **61 ms** | **60 ms** |
| **Version 2, 4 cores** | **541 KB** | **-17%** | **26 ms** | **23 ms** |
| PNG (Pillow) | 649 KB | | 100 ms | 11 ms |
| WebP, lossless | 461 KB | -29% | 198 ms | 8 ms |
| JPEG XL, lossless | 412 KB | -37% | 510 ms | 100 ms |

Exact copies of photos are smaller than PNG (on all 29 photos tested) and quick to save, but WebP and JPEG XL are smaller still, and PNG opens
faster. **For text and screenshots use something else.** Written with `--q 2.5 --most 0`; the other formats ran on one core.

### Different kinds of pictures, and a second measure

![Size of version 2 against six formats, for four kinds of pictures and two quality measures](images/v2/kinds.png)

- **The measure matters.** At equal SSIM, version 2 is no smaller than version 1, and WebP is about equal on two of the three photo sets. SSIM
  compares only the brightness in small windows; SSIMULACRA2 also looks at colour and was fitted to people's judgements.
- **Note on the settings.** Eight settings at the top of the code are defaults picked by hand: `SMALLEST`, `MEMORY`, `CARRY`, `QUIET`, `WORTH`,
  `CONTRAST`, `COLOUR_STEP` and `PULL`. I tried a few values for each, mostly on Kodak photos, and kept a middle one. `SMALLEST`, `WORTH` and
  `CONTRAST` were also compared on CLIC photos, some of which are in these results. I don't consider this fine-tuning, and nothing was trained.
- AVIF makes smaller files in every column, and far smaller ones for text.

### SSIM: the same photos at other qualities

Size of version 2 against each format, 24 Kodak photos at equal SSIM of the brightness:

| SSIM | JPEG | JPEG 2000 | WebP | JPEG XL | AVIF | version 1 |
|---|---|---|---|---|---|---|
| 0.90 | -24% | -10% | +2% | -5% | +28% | -1% |
| 0.92 | -26% | -9% | +3% | -3% | +27% | -1% |
| 0.94 | -26% | -8% | +3% | -1% | +24% | 0% |
| 0.97 | -27% | -7% | +3% | +3% | +18% | +1% |

And at equal SSIMULACRA2 score:

| Score | JPEG | JPEG 2000 | WebP | JPEG XL | AVIF | version 1 |
|---|---|---|---|---|---|---|
| 50 | -29% | -24% | -15% | +2% | +18% | -18% |
| 60 | -25% | -22% | -14% | +4% | +17% | -17% |
| 70 | -24% | -20% | -13% | +4% | +15% | -15% |
| 80 | -25% | -18% | -15% | +3% | +6% | -13% |

### Large photos: speed

![Opening and saving times for photos of about 10 million pixels](images/v2/large_speed.png)

Opening at half size reads only part of the file, so it is quick even on one core.

### Does it get better with more pixels?

Only against JPEG and WebP. The same 14 CLIC photos at three sizes, SSIMULACRA2 of 70:

| Width and height | JPEG | WebP | JPEG 2000 | AVIF | JPEG XL |
|---|---|---|---|---|---|
| a quarter | -33% | -21% | -29% | +9% | -8% |
| half | -38% | -25% | -28% | +8% | -5% |
| full (2.7 million pixels) | -39% | -26% | -23% | +13% | +3% |

### Better JPEG writers

The other tables compare with the default JPEG writer, libjpeg-turbo, because that is what Pillow and many other programs and libraries use.
mozjpeg and jpegli are newer writers that make smaller files, which any JPEG reader can open. Version 2 is smaller than those too, but by less.
Size of version 2 at equal SSIMULACRA2 score, 24 Kodak photos (in brackets: on how many photos it is smaller):

| Score | libjpeg-turbo (default) | mozjpeg 4.1.5 | jpegli 0.11.1 |
|---|---|---|---|
| 50 | -29% (24) | -14% (23) | -9% (18) |
| 60 | -24% (24) | -12% (22) | -8% (20) |
| 70 | -22% (24) | -12% (24) | -8% (24) |
| 80 | -23% (24) | -17% (24) | -13% (24) |

For every photo and writer, the smaller of two JPEG colour settings (4:2:0 and 4:4:4) was used, and progressive files for libjpeg-turbo. That is why
the first column differs a little from the other tables. Not compared at equal SSIM.

### How much does the guessing save?

The same program with the guesses switched off in both writer and reader (every guess is 0). The squares, the rounding, the coder and the
rule for dropping small numbers stay the same. Tested on 27 full-size CLIC photos that were not used to choose any setting. File size compared
with no guessing, at equal quality:

| Guesses switched on | SSIMULACRA2 70 | SSIM 0.94 | Equal error (RMSE 4) |
|---|---|---|---|
| smooth only | -24% | -23% | -30% |
| chessboard only | -11% | -14% | -10% |
| colour only | -6% | -5% | -12% |
| smooth + chessboard | -26% | -24% | -31% |
| smooth + diagonal | -25% | -24% | -31% |
| smooth + colour | -27% | -25% | -35% |
| **all (version 2)** | **-31%** | **-29%** | **-38%** |

- Most of the gain comes from the smooth guess.
- It depends on the photo: from 5% to 53% smaller at a score of 70, with a median of 28%. On 12 Kodak photos the average is 17%.
- The settings were chosen with the guesses on. With settings tuned for the version without guesses, used in both, the gain is about the same: 31%, 28% and 38%.
- The chessboard order stays on in every row; only the guess from the finished neighbours is switched off.
- Not every photo reaches every quality: 27 photos at the score of 70, 18 to 24 at the SSIM, 23 to 25 at the error.

## Limits

- No panel of people judged the pictures. SSIMULACRA2 was calculated with an unofficial Python version.
- Weak on drawings, screenshots and text.
- No transparency, no colour profiles, no metadata, 8 bits per colour going in.
- The file format is experimental and may change.
- The writer and the reader must round in exactly the same way, so files are only safe between machines that calculate standard 32-bit and
  64-bit floating point without merged multiply-add (that is why `-ffp-contract=off` is there).

## Earlier work

I built my version as a simple combination of known ideas. The search for earlier work was short, so please tell me if something
is missing.

| Our step | Earlier source / work |
|---|---|
| Hiding mistakes in busy places | "activity masking" in video writers such as x264, and JPEG XL |
| Averages and differences of squares | [Alfréd Haar](https://mathshistory.st-andrews.ac.uk/Biographies/Haar/), 1909 |
| Guessing the differences from neighbouring averages | average interpolation (Donoho); lifting wavelets, for example [Claypoole, Davis, Sweldens and Baraniuk](https://geoffdavis.net/papers/NLLift.pdf) |
| Storing only the mistake of a smooth guess | the "squeeze" transform of [JPEG XL](https://arxiv.org/pdf/2506.05987), the closest relative found |
| Colour that follows brightness, worked out by the reader | [predicting chroma from luma](https://arxiv.org/html/1603.03482.pdf), and modern video formats |
| Skipping empty areas | zerotrees (Shapiro, 1993) |
| Several picture sizes in one file | JPEG 2000 |

The photos shown here come from the [Kodak test set](https://r0k.us/graphics/kodak/). The larger test photos are from
[CLIC](https://www.compression.cc/) and [imagecompression.info](https://imagecompression.info/test_images/). The pictures directly in `images/` belong to version 1 and to the
blog post about it; those in `images/v2/` are new.

## Licence

Copyright 2026 eran-str. Licensed under the [Apache License 2.0](LICENSE). The photos in `images/` are from the Kodak test set and are not
covered by it.
