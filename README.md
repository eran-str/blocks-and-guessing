# Blocks and guessing

A small image compressor. It cuts a photo into smaller and smaller squares, **guesses every cut before looking, and stores only the
mistakes**. Fixed formulas, no AI, nothing trained.

![The same photo at the same file size: JPEG on the left, this compressor on the right](images/same_size.png)

*The same photo at the same file size (8.7 KB). Both are squeezed far too hard, to make the difference easy to see.*

This is an experiment, not a replacement for the formats you use. Its files are smaller than JPEG and close to WebP, but AVIF and
JPEG XL do better, and opening a photo is slow. See [the results](#results).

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

Each mistake is divided by a step and rounded. The setting `q` is the step for the smallest squares; larger squares get finer steps,
because an error there covers more pixels. Most numbers become 0.

![Where numbers have to be stored, in white, for three methods](images/black_white.png)

*White = something has to be stored. Guessing turns most of the blurry background black.*

An arithmetic coder writes the numbers. It looks at the finished numbers nearby to estimate how likely a zero is, so an expected zero costs
much less than one bit. Areas of 16x16 squares without any correction get a single mark and are skipped. The writer also replaces a number
by a smaller one when that saves more bytes than it costs in quality.

### 4. One file, many sizes

The file is sorted from large squares to small ones, so its beginning is already a complete small picture.

![A lighthouse appearing step by step while more of one file is read](images/growing.png)

## Use it

You need Python 3, `gcc` and the packages in `requirements.txt`. The C code is compiled automatically on first use. Tested on Linux only.

```bash
pip install -r requirements.txt

python squares_fast.py encode photo.png photo.sqr --q 11         # smaller q = better quality, larger file
python squares_fast.py decode photo.sqr back.png
python squares_fast.py decode photo.sqr small.png --smaller 1    # half the width and height

python test_squares.py                                           # C and Python must give identical files
```

`squares.py` takes the same commands and is easier to read, but about 6 times slower. It has two extra options for `decode`:
`--sharp` (with `--smaller`: a sharper small picture that uses the whole file) and `--bits 10` (finer pixel values, saved as a 16-bit PNG).

From Python:

```python
import squares_fast
data, shown = squares_fast.encode(picture, 11)      # picture: uint8 array, height x width x 3
picture = squares_fast.decode(data)
```

Without Python, reading and writing `.ppm` pictures:

```bash
gcc -O3 -march=native -ffp-contract=off -DPROGRAM squares.c -o squares -lm
./squares encode photo.ppm photo.sqr 11
./squares decode photo.sqr back.ppm
```

| File | What it is |
|---|---|
| `squares.py` | the whole method in Python, to read |
| `number_coder.c` | the arithmetic coder used by `squares.py` |
| `squares.c` | the whole method in C, to use |
| `squares_fast.py` | Python commands for `squares.c` |
| `test_squares.py` | checks that both write the same files |

## Results

24 Kodak photos (768x512), one processor core, every format at about the same similarity score (SSIM of the brightness, 0.92):

![File size, saving and opening times of seven image formats](images/scoreboard.png)

SSIM is a simple score. At equal **SSIMULACRA2**, which is fitted to what people see, the picture changes. Size of these files against:

| JPEG | JPEG 2000 | WebP | JPEG XL | AVIF |
|---|---|---|---|---|
| 9% to 18% smaller | 5% to 6% smaller | 1% smaller to 11% larger | 18% to 25% larger | 25% to 51% larger |

JPEG wins on some of the photos with this score.

![A lighthouse in five formats at about 14 KB](images/formats.png)

## Limits

- Tested on 24 photos of one size. No drawings, screenshots or text, and no panel of people judged the pictures.
- No transparency, no colour profiles, no metadata, 8 bits per colour going in.
- The file format is experimental and may change.
- The writer and the reader must round in exactly the same way, so files are only safe between machines that calculate standard 64-bit
  floating point without merged multiply-add (that is why `-ffp-contract=off` is there).
- The parts are known ideas, combined and tuned. JPEG XL has a mode called "squeeze" that also guesses differences from averages, JPEG 2000
  also opens at several sizes, and skipping empty areas goes back to zerotrees (1993).

The photos come from the [Kodak test set](https://r0k.us/graphics/kodak/).

## Licence

Copyright 2026 eran-str. Licensed under the [Apache License 2.0](LICENSE). The photos in `images/` are from the Kodak test set and are not
covered by it.
