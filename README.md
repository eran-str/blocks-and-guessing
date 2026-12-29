# Blocks and guessing

A small image compressor. It cuts a photo into smaller and smaller squares, **guesses every cut before looking, and stores only the
mistakes**. Fixed formulas, no AI, nothing trained.

![The same photo at the same file size: JPEG on the left, this compressor on the right](images/v2/same_size.png)

*The same photo at about the same file size (8.7 and 8.5 KB). Both are squeezed far too hard, to make the difference easy to see.*

This is an experiment, not a replacement for the formats you use. At the same SSIMULACRA2 score its files are smaller than those of
JPEG (Pillow), WebP and JPEG 2000. AVIF and JPEG XL still do better on most photos, and opening a photo at full size is slow.
See [the results](#results).

**This is version 2:** new code, a new file format, exact copies, several cores. It cannot open files of version 1; that program is in
the history of this repository (commit `768ecac`).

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

### 3. Store the mistakes

Each mistake is divided by a step and rounded. The setting `q` decides the step. Larger squares get finer steps, because an error there
covers more pixels, and the two smallest sizes get a little coarser ones, because the eye notices mistakes there least. Most numbers
become 0.

![Where numbers have to be stored, in white, for three methods](images/black_white.png)

*White = something has to be stored. Guessing turns most of the blurry background black. (Drawn with version 1.)*

An arithmetic coder writes the numbers. It looks at the finished numbers nearby to estimate how likely a zero is, so an expected zero costs
much less than one bit. Areas of 16x16 squares without any correction get a single mark and are skipped. The writer also replaces a number
by a smaller one when that saves more bytes than it costs in quality.

### 4. One file, many sizes

The file is sorted from large squares to small ones, so its beginning is already a complete small picture.

![A lighthouse appearing step by step while more of one file is read](images/v2/growing.png)

### 5. If you want: a promise for every pixel

With `--most 2`, no pixel value is off by more than 2: a last step stores what is still too far away. `--most 0` gives an exact copy.

## The code

| Way | How often | What happens |
|---|---|---|
| up, writer only | once | `cut`: pixels -> averages of 2x2 -> of 4x4 -> ... -> one square |
| down, writer | once | `rebuild`: guess, store the mistakes, `join` |
| down, reader | once | `rebuild`: guess, read the mistakes, `join` |

The writer has to walk down like the reader, because both must guess from the same, slightly wrong picture.

`squares.py` and `squares.c` have the same functions in the same order and write exactly the same files. Start with `squares.py`.

## Use it

Blocks + guessing files end in **`.sqg`** (square + guess), because `.bkg` is already taken by other programs.

You need Python 3, `gcc` with OpenMP and the packages in `requirements.txt`. The C code is compiled automatically on first use. Tested on
Linux only.

```bash
pip install -r requirements.txt

python squares_fast.py encode photo.png photo.sqg                 # --q 6.5 is the default; smaller = better quality, larger file
python squares_fast.py encode photo.png exact.sqg --q 2.5 --most 0       # an exact copy (it is smallest at about q 2.5)
python squares_fast.py decode photo.sqg back.png
python squares_fast.py decode photo.sqg small.png --halvings 1    # half the width and height; 2 = a quarter, ...

python test_squares.py                                            # C and Python must give identical files
```

`squares.py` takes the same commands, but needs seconds instead of milliseconds.

| `--q` | 12.3 | 9.2 | **6.6** | 4.0 | 2.8 |
|---|---|---|---|---|---|
| average SSIMULACRA2 score, 24 Kodak photos | 50 | 60 | **70** | 80 | 85 |

From Python:

```python
import squares_fast
data, shown = squares_fast.encode(picture, q=6.5)      # picture: uint8 array, height x width x 3
picture = squares_fast.decode(data)
```

Without Python, reading and writing `.ppm` pictures:

```bash
gcc -O3 -march=native -ffp-contract=off -fopenmp -DPROGRAM squares.c -o squares -lm
./squares encode photo.ppm photo.sqg 6.5
./squares decode photo.sqg back.ppm
```

| File | What it is |
|---|---|
| `squares.py` | **start here to read:** the whole method in Python |
| `squares.c` | the same method in C, to use |
| `squares_fast.py` | Python commands for `squares.c` |
| `test_squares.py` | checks that both write the same files |

## Results

24 Kodak photos (768x512), one processor core, every format at about the same **SSIMULACRA2** score, which is fitted to what people see:

![File size, saving and opening times of seven image formats](images/v2/scoreboard.png)

File size of version 2 against each format at exactly the same score (minus = version 2 is smaller):

| Photos, score | JPEG (Pillow) | WebP | JPEG 2000 | JPEG XL | AVIF | version 1 |
|---|---|---|---|---|---|---|
| 24 Kodak photos, 70 | -24% | -13% | -20% | +4% | +15% | -15% |
| 14 larger photos (CLIC, 2.7 million pixels), 70 | -39% | -26% | -23% | +3% | +13% | -13% |
| the same larger photos, 80 | -36% | -31% | -24% | +4% | +3% | -11% |

**The measure matters.** At equal SSIM of the brightness, version 2 is no smaller than version 1 on the Kodak photos, and WebP is 2% to 3%
smaller than both. Some settings were chosen with SSIMULACRA2 on 12 of the Kodak photos; none of the larger photos were used for that. Better
JPEG writers such as mozjpeg and jpegli were not compared with version 2. Version 1 files were 4% to 12% larger than theirs at scores of 50 to 70.

![A lighthouse in six formats at about 14 KB](images/v2/formats.png)

### Exact copies

`--q 2.5 --most 0`, every copy checked pixel by pixel. Averages; the other formats on one core:

| 24 Kodak photos | Size | Save | Open |
|---|---|---|---|
| **Version 2, 1 core** | **541 KB** | **61 ms** | **60 ms** |
| **Version 2, 4 cores** | **541 KB** | **26 ms** | **23 ms** |
| PNG (Pillow) | 649 KB | 100 ms | 11 ms |
| WebP, lossless | 461 KB | 198 ms | 8 ms |
| JPEG XL, lossless | 412 KB | 510 ms | 100 ms |

So on photos it is 17% smaller than PNG and quick to save, but WebP and JPEG XL are smaller still. **For screenshots and text use something
else:** on 7 such pictures an exact copy took 348 KB, against 113 KB for PNG and 50 KB for WebP.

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
| Averages and differences of squares | [Alfréd Haar](https://mathshistory.st-andrews.ac.uk/Biographies/Haar/), 1909 |
| Guessing the differences from neighbouring averages | average interpolation (Donoho); lifting wavelets, for example [Claypoole, Davis, Sweldens and Baraniuk](https://geoffdavis.net/papers/NLLift.pdf) |
| Storing only the mistake of a smooth guess | the "squeeze" transform of [JPEG XL](https://arxiv.org/pdf/2506.05987), the closest relative found |
| Colour that follows brightness, worked out by the reader | [predicting chroma from luma](https://arxiv.org/html/1603.03482.pdf), and modern video formats |
| Skipping empty areas | zerotrees (Shapiro, 1993) |
| Several picture sizes in one file | JPEG 2000 |

The photos come from the [Kodak test set](https://r0k.us/graphics/kodak/). The pictures directly in `images/` belong to version 1 and to the
blog post about it; those in `images/v2/` are new.

## Licence

Copyright 2026 eran-str. Licensed under the [Apache License 2.0](LICENSE). The photos in `images/` are from the Kodak test set and are not
covered by it.
