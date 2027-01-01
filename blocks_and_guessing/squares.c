/* Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0 */
/* Image compressor, version 2.3: cut the picture into smaller and smaller squares, guess every cut, store only what the
 * guess missed.
 *
 *   encode:  1. bottom up, once:  cut()      pixels -> averages of 2x2 -> of 4x4 -> ... and the true differences
 *            2. top down, once:   rebuild()  guess the differences of every square, store the mistakes, join
 *   decode:     top down, once:   rebuild()  the same function: it reads the mistakes instead of storing them
 *
 * squares.py is the same program in Python, with the same function names in the same order, and it writes the same files.
 *
 * Writer and reader must make exactly the same guesses, so every rounding must be equal on all computers. That is why
 * everything uses 32-bit floats in a fixed order, and why the program must be compiled WITHOUT -ffast-math and WITH
 * -ffp-contract=off:
 *     gcc -O3 -march=native -ffp-contract=off -fno-trapping-math -fopenmp -DPROGRAM squares.c -o squares -lm
 *     ./squares encode photo.ppm photo.sqg [q] [most]        ./squares decode photo.sqg back.ppm [halvings]
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <sys/mman.h>
#endif
#ifdef _OPENMP
#include <omp.h>
#endif

/* The settings. "Writer only" ones can change without making old files unreadable. */
static const float COLOUR_STEP = 1.5f; /* colours are rounded more coarsely than brightness */
static const float SMALLEST = 1.45f;   /* so are the smallest squares (the next size by the root of this): the eye notices it least there */
static const float PULL = .0525f;      /* stored numbers are pulled a little towards 0, where most true values are */
static const float WORTH = .02f;       /* writer only: error (in steps squared) that one bit must save */
static const float CONTRAST = 10;      /* writer only: a bit must save twice as much at this contrast: mistakes are hidden there */
static const float QUIET = .8f;        /* writer only: a square is empty if the smooth guess misses by less (in steps) */
static const int MEMORY = 127;         /* a chance follows about this many of the last answers */
static const int CARRY = 12;           /* a new level trusts the chances of the level before like this many answers */
enum { SIDE = 16 };             /* empty squares are marked in groups of 16x16 */
enum { STRIP = 64 };            /* every 64 rows of squares are stored apart, so that several cores can work at once */
enum { TOP = 14, GROUPS = 63 }; /* numbers up to 14 are coded one by one, in 63 groups with their own chances */
enum { LEVELS = 17, HEAD = 8, BORDER = 2 };


/* ==================== 1. yes/no answers <-> bytes (arithmetic coder) ==================== */

typedef struct {
    uint32_t low, high, value;
    uint8_t *bytes;
    int64_t at, size;
    int writing;
} Coder;
typedef struct {
    uint16_t yes, seen; /* how likely "yes" is (of 65536), and after how many answers */
} Chance;
static uint32_t RATE[256]; /* how far one answer moves a chance */
static int32_t COST[4096]; /* price of an answer with this chance, in 1/65536 bit */

static void __attribute__((constructor)) fill_tables(void) {
    for (int i = 0; i < 256; i++) RATE[i] = 131072 / (2 * i + 3);
    for (int i = 0; i < 4096; i++) COST[i] = (int32_t)(.5 - 65536 * log2((i + .5) / 4096));
}

static void make_room(Coder *c, int64_t more) {
    if (c->writing && c->at + more > c->size) c->bytes = realloc(c->bytes, c->size = 2 * c->size + more);
}

/* The range low..high is divided in proportion to the chance; the answer picks one part. Writer: give the
 * answer. Reader: get it. */
static inline int code(Coder *c, int answer, uint32_t yes) {
    uint32_t middle = c->low + (uint32_t)(((uint64_t)(c->high - c->low) * yes) >> 16);
    if (!c->writing) answer = c->value <= middle;
    if (answer)
        c->high = middle;
    else
        c->low = middle + 1;
    while ((c->low ^ c->high) < 1u << 24) { /* the first byte is certain */
        if (c->writing)
            c->bytes[c->at++] = c->high >> 24;
        else {
            c->value = c->value << 8 | (c->at < c->size ? c->bytes[c->at] : 0);
            c->at++;
        }
        c->low <<= 8;
        c->high = c->high << 8 | 255;
    }
    return answer;
}

/* The same, with a chance that learns from every answer. */
static inline int learn(Coder *c, int answer, Chance *chance) {
    answer = code(c, answer, chance->yes);
    int32_t p = chance->yes + (((answer ? 65535 : 0) - chance->yes) * (int64_t)RATE[chance->seen] >> 16);
    chance->yes = p < 32 ? 32 : p > 65503 ? 65503 : p;
    if (chance->seen < MEMORY) chance->seen++;
    return answer;
}

/* A whole number: "more than 0? more than 1? ..." up to 14, then the rest as (number of digits, digits), then
 * the sign. */
static inline int code_number(Coder *c, int number, Chance (*chance)[GROUPS], int group) {
    int size = abs(number), n = 0, digits = 0;
    while (n < TOP && learn(c, size > n, &chance[n][group])) n++;
    if (n == TOP) {
        int rest = size - TOP + 1, value = 1;
        while (digits < 24 && learn(c, rest >> (digits + 1) > 0, &chance[TOP][digits])) digits++;
        for (int i = digits - 1; i >= 0; i--) value = value << 1 | code(c, rest >> i & 1, 32768);
        n += value - 1;
    }
    return n && code(c, number < 0, 32768) ? -n : n;
}

/* Writer only: a smaller number than the nearest one, if it saves more bits than it costs in error. */
static int choose(float wanted, Chance (*chance)[GROUPS], int group, float worth) {
    double size = fabsf(wanted), bits = 0, best = 1e300;
    int nearest = (int)(size + .5 + PULL), pick = 0;
    if (nearest > TOP) return wanted < 0 ? -nearest : nearest;
    for (int n = 0; n <= nearest; n++) {
        int yes = n < TOP ? chance[n][group].yes >> 4 : 0;
        double miss = size - (n ? n - PULL : 0),
               price = miss * miss + worth * (bits + COST[4095 - yes] / 65536. + (n > 0));
        if (price < best) {
            best = price;
            pick = n;
        }
        bits += COST[yes] / 65536.;
    }
    return wanted < 0 ? -pick : pick;
}


/* ==================== 2. grids of values, with a border of 2 ==================== */

typedef struct {
    char *all, *start; /* start = the first address in `all` that is a multiple of 2 MB */
    size_t used, size;
} Memory;
typedef struct {
    float *first;
    int height, width;
    int64_t next; /* distance from row to row */
} Grid;
typedef struct { /* the same for sizes of stored numbers, at most 255 */
    uint8_t *first;
    int height, width;
    int64_t next;
} Small;

static inline float *row(Grid g, int y) { return g.first + y * g.next; }
static inline uint8_t *line(Small g, int y) { return g.first + y * g.next; }

/* All memory is taken once and handed out in order. Setting `used` back gives everything after that point free
 * again. */
static void *take(Memory *m, size_t bytes) {
    void *p = m->start + m->used;
    m->used += (bytes + 127) & ~(size_t)63;
    if (m->used > m->size) {
        fprintf(stderr, "squares: memory was planned too small\n");
        abort();
    }
    return p;
}
static Grid grid(Memory *m, int height, int width) {
    int64_t next = (width + 2 * BORDER + 15) & ~15;
    float *p = take(m, sizeof(float) * next * (height + 2 * BORDER));
    return (Grid){p + BORDER * next + BORDER, height, width, next};
}
static Small small(Memory *m, int height, int width) {
    int64_t next = (width + 2 * BORDER + 63) & ~63;
    size_t bytes = next * (height + 2 * BORDER);
    uint8_t *p = memset(take(m, bytes), 0, bytes);
    return (Small){p + BORDER * next + BORDER, height, width, next};
}

static void repeat_edges(Grid g) {
    for (int y = 0; y < g.height; y++) {
        float *r = row(g, y);
        r[-2] = r[-1] = r[0];
        r[g.width] = r[g.width + 1] = r[g.width - 1];
    }
    for (int i = 1; i <= BORDER; i++) {
        memcpy(row(g, -i) - BORDER, row(g, 0) - BORDER, g.next * sizeof(float));
        memcpy(row(g, g.height - 1 + i) - BORDER, row(g, g.height - 1) - BORDER, g.next * sizeof(float));
    }
}

enum { MANY = 2 * STRIP }; /* fewer rows than this are not worth several cores */
static int CORES = 1;      /* used only when compiled with -fopenmp */
void squares_cores(int cores) { CORES = cores < 1 ? 1 : cores; }
static void __attribute__((constructor)) count_cores(void) {
#ifdef _OPENMP
    squares_cores(omp_get_num_procs() < 4 ? omp_get_num_procs() : 4); /* more than 4 did not help in our tests */
#endif
}


/* ==================== 3. one cut: four points <-> their average and three differences ==================== */

typedef struct {
    Grid way[3]; /* top - bottom, left - right, one diagonal - the other */
} Differences;

static Differences differences(Memory *m, int height, int width) {
    Differences d;
    for (int j = 0; j < 3; j++) d.way[j] = grid(m, height, width);
    return d;
}

/* A last row or column without a partner is compared with itself. */
static void cut(Grid points, Grid average, Differences difference) {
    int pairs = points.width / 2;
#pragma omp parallel for num_threads(CORES) if (average.height >= MANY)
    for (int y = 0; y < average.height; y++) {
        const float *up = row(points, 2 * y), *down = 2 * y + 1 < points.height ? row(points, 2 * y + 1) : up;
        float *restrict m = row(average, y), *restrict tb = row(difference.way[0], y),
                        *restrict lr = row(difference.way[1], y), *restrict di = row(difference.way[2], y);
#define CUT(x, a, b, c, d)                                                                                             \
    {                                                                                                                  \
        float A = a, B = b, C = c, D = d;                                                                              \
        m[x] = (A + B + C + D) / 4;                                                                                    \
        tb[x] = (A + B - C - D) / 4;                                                                                   \
        lr[x] = (A - B + C - D) / 4;                                                                                   \
        di[x] = (A - B - C + D) / 4;                                                                                   \
    }
        for (int x = 0; x < pairs; x++) CUT(x, up[2 * x], up[2 * x + 1], down[2 * x], down[2 * x + 1])
        if (pairs < average.width) CUT(pairs, up[2 * pairs], up[2 * pairs], down[2 * pairs], down[2 * pairs])
    }
}

static void join(Grid average, Differences difference, Grid points) {
#pragma omp parallel for num_threads(CORES) if (average.height >= MANY)
    for (int y = 0; y < average.height; y++) {
        const float *m = row(average, y), *tb = row(difference.way[0], y), *lr = row(difference.way[1], y),
                    *di = row(difference.way[2], y);
        /* a row or column too many falls into the border */
        float *restrict up = row(points, 2 * y), *restrict down = row(points, 2 * y + 1);
        for (int x = 0; x < average.width; x++) {
            up[2 * x] = m[x] + tb[x] + lr[x] + di[x];
            up[2 * x + 1] = m[x] + tb[x] - lr[x] - di[x];
            down[2 * x] = m[x] - tb[x] + lr[x] - di[x];
            down[2 * x + 1] = m[x] - tb[x] - lr[x] + di[x];
        }
    }
}


/* ==================== 4. guesses ==================== */

/* Draw a smooth curve through the averages, and see which differences it would give. */
static void guess(Grid points, Differences out) {
    static const float A = -.0234375f, B = .2265625f, C = .8671875f, D = -.0703125f;
    int width = points.width;
#pragma omp parallel for num_threads(CORES) if (points.height >= MANY)
    for (int y = 0; y < points.height; y++) {
        const float *p2 = row(points, y - 2), *p1 = row(points, y - 1), *p0 = row(points, y), *n1 = row(points, y + 1),
                    *n2 = row(points, y + 2);
        float *restrict tb = row(out.way[0], y), *restrict lr = row(out.way[1], y), *restrict di = row(out.way[2], y);
        /* the two finer rows, a piece at a time */
        enum { PART = 256 };
        float upper[PART + 4], lower[PART + 4];
        for (int from = 0; from < width; from += PART) {
            int n = width - from < PART ? width - from : PART;
            float *restrict u = upper + 2, *restrict l = lower + 2;
            for (int i = -2; i < n + 2; i++) {
                int x = from + i;
                u[i] = A * p2[x] + B * p1[x] + C * p0[x] + D * n1[x];
                l[i] = A * n2[x] + B * n1[x] + C * p0[x] + D * p1[x];
            }
            for (int i = 0; i < n; i++) {
                float a = A * u[i - 2] + B * u[i - 1] + C * u[i] + D * u[i + 1],
                      b = A * u[i + 2] + B * u[i + 1] + C * u[i] + D * u[i - 1];
                float c = A * l[i - 2] + B * l[i - 1] + C * l[i] + D * l[i + 1],
                      d = A * l[i + 2] + B * l[i + 1] + C * l[i] + D * l[i - 1];
                int x = from + i;
                tb[x] = (a + b - c - d) / 4;
                lr[x] = (a - b + c - d) / 4;
                di[x] = (a - b - c + d) / 4;
            }
        }
    }
}

/* Better guess for squares whose 4 neighbours are finished: trust the direction in which the picture changes
 * least. */
static void side_guess(Grid points, Grid difference, Grid smooth, int left_right, Grid out) {
    int64_t across = left_right ? 1 : points.next, along = left_right ? points.next : 1,
         across_d = left_right ? 1 : difference.next, along_d = left_right ? difference.next : 1;
    int height = points.height, width = points.width;
#pragma omp parallel for num_threads(CORES) if (height >= MANY)
    for (int y = 0; y < height; y++) {
        const float *m = row(points, y), *d = row(difference, y), *s = row(smooth, y);
        float *restrict g = row(out, y);
        if (y == 0 || y == height - 1) {
            memcpy(g, s, width * sizeof(float));
            continue;
        }
        for (int x = 1; x < width - 1; x++) {
            /* the neighbours have the same difference */
            float same = (d[x - along_d] + d[x + along_d]) / 2;
            /* a straight line between the two nearest halves */
            float slope = ((m[x - across] - d[x - across_d]) - (m[x + across] + d[x + across_d])) / 6;
            float change_along = fabsf(m[x - along] - m[x]) + fabsf(m[x + along] - m[x]) + 1,
                  change_across = fabsf(m[x - across] - m[x]) + fabsf(m[x + across] - m[x]) + 1;
            g[x] = (same * change_across + slope * change_along) / (change_along + change_across);
        }
        g[0] = s[0];
        g[width - 1] = s[width - 1];
    }
}

/* The diagonal difference, from the finished differences around the square. */
static void diagonal_guess(Differences difference, Grid out) {
    repeat_edges(difference.way[0]);
    repeat_edges(difference.way[1]);
#pragma omp parallel for num_threads(CORES) if (out.height >= MANY)
    for (int y = 0; y < out.height; y++) {
        const float *tb = row(difference.way[0], y), *above = row(difference.way[1], y - 1),
                    *below = row(difference.way[1], y + 1);
        float *restrict g = row(out, y);
        for (int x = 0; x < out.width; x++) g[x] = (tb[x - 1] - tb[x + 1] + above[x] - below[x]) * .07421875f;
    }
}

/* Colours usually change where brightness changes: add (correction of the brightness) x (how much colour
 * followed brightness nearby). */
static void follow_brightness(Grid bright, Differences correction, Grid colour, Differences out) {
#pragma omp parallel for num_threads(CORES) if (colour.height >= MANY)
    for (int y = 0; y < colour.height; y++) {
        const float *b[3], *c[3];
        for (int i = 0; i < 3; i++) {
            b[i] = row(bright, y + i - 1);
            c[i] = row(colour, y + i - 1);
        }
        enum { PART = 256 };
        float column[4][PART + 2];
        for (int from = 0; from < colour.width; from += PART) {
            int n = colour.width - from < PART ? colour.width - from : PART;
            /* sums over 3 rows, then below over 3 columns */
            for (int i = 0; i < n + 2; i++) {
                int x = from + i - 1;
                float b0 = b[0][x], b1 = b[1][x], b2 = b[2][x], c0 = c[0][x], c1 = c[1][x], c2 = c[2][x];
                column[0][i] = b0 + b1 + b2;
                column[1][i] = c0 + c1 + c2;
                column[2][i] = b0 * c0 + b1 * c1 + b2 * c2;
                column[3][i] = b0 * b0 + b1 * b1 + b2 * b2;
            }
            for (int i = 0; i < n; i++) {
                int x = from + i;
                float mean[4];
                for (int k = 0; k < 4; k++) mean[k] = (column[k][i] + column[k][i + 1] + column[k][i + 2]) / 9;
                float ratio = (mean[2] - mean[0] * mean[1]) / (mean[3] - mean[0] * mean[0] + 20);
                ratio = ratio < -1.5f ? -1.5f : ratio > 1.5f ? 1.5f : ratio;
                for (int j = 0; j < 3; j++) row(out.way[j], y)[x] += ratio * row(correction.way[j], y)[x];
            }
        }
    }
}


/* ==================== 5. store or read what the guesses missed ==================== */

typedef struct {          /* brightness or one colour, as far as writer and reader both know it */
    Grid points, before;  /* the picture so far, and one level earlier */
    Small size[3], empty; /* sizes of the numbers stored in the last level, and its empty squares */
    Grid average[LEVELS + 1];
    Differences truth[LEVELS]; /* writer only: from the way up */
} Channel;
typedef Chance Chances[TOP + 1][GROUPS];
typedef struct {
    int writing, height, width, levels;
    float q;
    Memory memory;
    Channel channel[3];
    Differences correction; /* what the last level added to the smooth guess of the brightness */
    Coder *coder;           /* one for every strip of the present level */
    Chances *chances;       /* the same */
    int strips;
    float *worth; /* writer only: WORTH for every 8x8 pixels */
    Chances learned[3][5]; /* the chances at the end of the level before */
} Codec;

static int halved(int size, int times) { return (int)(((int64_t)size + ((int64_t)1 << times) - 1) >> times); }
static int middle(int square, int left, int size) {
    int64_t at = (int64_t)(2 * square + 1) << left;
    return at < size ? (int)at : size - 1;
}
static int strips_in(int rows) { return rows < 2 * STRIP ? 1 : rows / STRIP; }
static int strip_start(const Codec *s, int strip, int rows) { return strip == s->strips ? rows : strip * STRIP; }

/* One mark for every 16x16 squares: 1 = nothing is stored here. The writer decides from the smooth guess, before
 * going into details. */
static void mark_empty(Codec *s, int c, int level, float step, Differences expected, Small empty) {
    Channel *me = &s->channel[c];
    int height = me->points.height, width = me->points.width;
    Small before = me->empty, bright = s->channel[0].empty;
#pragma omp parallel for num_threads(CORES) schedule(dynamic) if (s->strips > 1)
    for (int strip = 0; strip < s->strips; strip++) {
        Chance chance[24];
        for (int i = 0; i < 24; i++) chance[i] = (Chance){32768, 0};
        int first = strip_start(s, strip, height) / SIDE, last = halved(strip_start(s, strip + 1, height), 4);
        make_room(&s->coder[strip], (int64_t)4 * (last - first) * empty.width + 64);
        for (int y = first; y < last; y++)
            for (int x = 0; x < empty.width; x++) {
                int quiet = 1, bottom = (y + 1) * SIDE < height ? (y + 1) * SIDE : height,
                    right = (x + 1) * SIDE < width ? (x + 1) * SIDE : width;
                for (int j = 0; j < 3 && s->writing; j++)
                    for (int b = y * SIDE; b < bottom && quiet; b++) {
                        const float *t = row(me->truth[level].way[j], b), *g = row(expected.way[j], b);
                        int loud = 0;
                        for (int a = x * SIDE; a < right; a++) loud |= fabsf(t[a] - g[a]) >= QUIET * step;
                        quiet = !loud;
                    }
                int around = line(empty, y)[x - 1] + 2 * (y > first ? line(empty, y - 1)[x] : 0) +
                             4 * line(before, y / 2)[x / 2] + (c ? 8 + 8 * line(bright, y)[x] : 0);
                line(empty, y)[x] = learn(&s->coder[strip], quiet, &chance[around]);
            }
    }
}

/* Where a number belongs: big or small neighbours (NEAR) and big or small numbers in the square around it (far). */
static uint8_t NEAR[3][64][32];
static void __attribute__((constructor)) fill_groups(void) {
    static const float LIMIT[8] = {.5f, 1.2f, 2.2f, 3.2f, 4.7f, 6.7f, 9.7f, 15}, WEIGHT[3] = {1, 1, .6f};
    for (int turn = 0; turn < 3; turn++)
        for (int sum = 0; sum < 64; sum++)
            for (int hint = 0; hint < 32; hint++)
                for (int i = 0; i < 8; i++) NEAR[turn][sum][hint] += 7 * (sum * WEIGHT[turn] + hint * .5f > LIMIT[i]);
}
static inline int at_most(int limit, int v) { return v < limit ? v : limit; }

/* far and hint for 16 squares of row y, starting at column `from`: what is known about them before looking at
 * finished neighbours. */
static void surroundings(const Codec *s, int c, int j, int y, int from, const float *guess, float step,
                         const Small *size, uint8_t *far, uint8_t *hint) {
    const uint8_t *big[3], *bright = line(s->channel[0].size[j], y) + from;
    float around[SIDE];
    /* the numbers of the larger square around it */
    for (int k = 0; k < 3; k++) big[k] = line(s->channel[c].size[k], y / 2) + from / 2;
    for (int i = 0; i < SIDE; i++)
        around[i] = big[j][i / 2] + .3f * (big[0][i / 2] + big[1][i / 2] + big[2][i / 2]) +
                    1.5f * fabsf(guess[from + i]) / step;
    /* colours: the number of the brightness here */
    if (c)
        for (int i = 0; i < SIDE; i++) around[i] += .7f * bright[i];
    for (int i = 0; i < SIDE; i++)
        far[i] = (around[i] > .15f) + (around[i] > .4f) + (around[i] > .8f) + (around[i] > 1.4f) + (around[i] > 2.4f) +
                 (around[i] > 4.5f);
    memset(hint, 0, SIDE);
    /* the ways that are already finished */
    for (int k = 0; k < j; k++) {
        const uint8_t *here = line(size[k], y) + from, *up = line(size[k], y - 1) + from,
                      *down = line(size[k], y + 1) + from;
        for (int i = 0; i < SIDE; i++)
            hint[i] = at_most(31, hint[i] + 2 * here[i] + up[i] + down[i] + here[i - 1] + here[i + 1]);
    }
}

/* Sizes of the finished neighbours in the same way. rows = finished rows above in this strip (the strip above
 * may not be ready). */
static inline int neighbours(const uint8_t *here, int64_t next, int turn, int rows) {
    const uint8_t *up = here - next, *down = here + next;
    int corners = rows ? up[-1] + up[1] : 0;
    if (turn == 0) return corners + 2 * (here[-1] + (rows ? up[0] : 0));
    if (turn == 1) return 2 * corners + here[-2] + (rows > 1 ? up[-next] : 0);
    return corners + 2 * (here[-1] + here[1] + up[0] + down[0]);
}

/* Correct the differences of one way (j) in one strip. turn 0: all squares; turn 1, then 2: the black and the
 * white squares of a chessboard. */
static void correct_strip(Codec *s, int c, int level, int j, int turn, float step, Grid guess, Grid out,
                          const Small *size, Small empty, int strip) {
    int left = s->levels - 1 - level, first = strip_start(s, strip, guess.height),
        last = strip_start(s, strip + 1, guess.height);
    /* squares with two halves inside the picture */
    int tall = j == 1 ? guess.height : halved(s->height, left) / 2,
        wide = j == 0 ? guess.width : halved(s->width, left) / 2;
    Chance (*chance)[GROUPS] = s->chances[strip];
    Coder coder = s->coder[strip];
    memcpy(chance, s->learned[c][turn == 2 ? j + 3 : j], sizeof(Chances));
    for (int i = 0; i <= TOP; i++)
        for (int g = 0; g < GROUPS; g++) chance[i][g].seen = at_most(CARRY, chance[i][g].seen);
    for (int y = first; y < at_most(tall, last); y++) {
        const float *g = row(guess, y), *truth = s->writing ? row(s->channel[c].truth[level].way[j], y) : NULL;
        float *o = row(out, y);
        make_room(&coder, (int64_t)64 * wide + 64);
        for (int from = 0; from < wide; from += SIDE) {
            int to = at_most(wide, from + SIDE), start = from + (turn ? (y + turn + 1) & 1 : 0), by = turn ? 2 : 1;
            uint8_t far[SIDE], hint[SIDE];
            /* the guess is good enough */
            if (line(empty, y / SIDE)[from / SIDE]) {
                for (int x = start; x < to; x += by) o[x] = g[x];
                continue;
            }
            surroundings(s, c, j, y, from, g, step, size, far, hint);
            for (int x = start; x < to; x += by) {
                uint8_t *here = line(size[j], y) + x;
                int number = 0,
                    group = NEAR[turn][at_most(63, neighbours(here, size[j].next, turn, y - first))][hint[x - from]] +
                            far[x - from];
                if (s->writing) {
                    /* the middle of this square, in pixels */
                    int down = middle(y, left, s->height), right = middle(x, left, s->width);
                    number = choose((truth[x] - g[x]) / step, chance, group,
                                    s->worth[down / 8 * halved(s->width, 3) + right / 8]);
                }
                number = code_number(&coder, number, chance, group);
                *here = at_most(255, abs(number));
                o[x] = number ? g[x] + (number > 0 ? number - PULL : number + PULL) * step : g[x];
            }
        }
    }
    s->coder[strip] = coder;
}

static void correct(Codec *s, int c, int level, int j, int turn, float step, Grid guess, Grid out, const Small *size,
                    Small empty) {
#pragma omp parallel for num_threads(CORES) schedule(dynamic) if (s->strips > 1)
    for (int strip = 0; strip < s->strips; strip++)
        correct_strip(s, c, level, j, turn, step, guess, out, size, empty, strip);
    memcpy(s->learned[c][turn == 2 ? j + 3 : j], s->chances[s->strips / 2], sizeof(Chances));
}


/* ==================== 6. the way down: from one square to single pixels ==================== */

/* Cut every square of one channel in four. */
static void refine(Codec *s, int c, int level) {
    Channel *me = &s->channel[c];
    Memory *m = &s->memory;
    Grid points = me->points;
    int height = points.height, width = points.width;
    /* levels still to come */
    int left = s->levels - 1 - level;
    /* big squares are stored more exactly */
    float step = s->q / (float)(1 << left) * (c ? COLOUR_STEP : 1) * (left == 0 ? SMALLEST : left == 1 ? sqrtf(SMALLEST) : 1);
    Grid finer = grid(m, halved(s->height, s->levels - level - 1), halved(s->width, s->levels - level - 1));
    Small size[3], empty = small(m, halved(height, 4), halved(width, 4));
    for (int j = 0; j < 3; j++) size[j] = small(m, height, width);
    if (c == 0) s->correction = differences(m, height, width);

    /* everything below is needed only here */
    size_t keep = m->used;
    Differences expected = differences(m, height, width), result = differences(m, height, width);
    Grid better = grid(m, height, width);
#pragma omp parallel for num_threads(CORES) if (height >= MANY)
    for (int y = 0; y < height; y++)
        for (int j = 0; j < 3; j++) memset(row(result.way[j], y), 0, width * sizeof(float));
    repeat_edges(points);
    guess(points, expected);
    if (c) follow_brightness(s->channel[0].before, s->correction, points, expected);
    mark_empty(s, c, level, step, expected, empty);
    if (c == 0) { /* brightness: half of the squares first, then better guesses for the rest */
        for (int j = 0; j < 2; j++) {
            correct(s, c, level, j, 1, step, expected.way[j], result.way[j], size, empty);
            side_guess(points, result.way[j], expected.way[j], j, better);
            correct(s, c, level, j, 2, step, better, result.way[j], size, empty);
        }
        diagonal_guess(result, better);
        correct(s, c, level, 2, 0, step, better, result.way[2], size, empty);
#pragma omp parallel for num_threads(CORES) if (height >= MANY)
        for (int y = 0; y < height; y++)
            for (int j = 0; j < 3; j++)
                for (int x = 0; x < width; x++)
                    row(s->correction.way[j], y)[x] = row(result.way[j], y)[x] - row(expected.way[j], y)[x];
    } else
        for (int j = 0; j < 3; j++) correct(s, c, level, j, 0, step, expected.way[j], result.way[j], size, empty);
    join(points, result, finer);

    m->used = keep;
    me->empty = empty;
    for (int j = 0; j < 3; j++) me->size[j] = size[j];
    me->before = points;
    me->points = finer;
}

/* Every level is stored apart: the number of bytes of each strip, then the strips. So a small picture needs only
 * the start of the file. */
static void open_level(Codec *s, int strips, const uint8_t **file, const uint8_t *end) {
    s->strips = strips;
    for (int i = 0; i < strips; i++) {
        uint8_t *bytes = s->writing ? s->coder[i].bytes : NULL;
        s->coder[i] = (Coder){0, 0xffffffffu, 0, bytes, 0, s->writing ? s->coder[i].size : 0, s->writing};
        make_room(&s->coder[i], 64);
    }
    if (s->writing) return;
    for (int i = 0; i < strips; i++)
        for (int shift = 0, more = 1; more && shift < 35; shift += 7) {
            int byte = *file < end ? *(*file)++ : 0;
            s->coder[i].size |= (int64_t)(byte & 127) << shift;
            more = byte > 127;
        }
    for (int i = 0; i < strips; i++) {
        Coder *c = &s->coder[i];
        if (c->size > end - *file) c->size = end - *file;
        c->bytes = (uint8_t *)*file;
        *file += c->size;
        for (; c->at < 4; c->at++) c->value = c->value << 8 | (c->at < c->size ? c->bytes[c->at] : 0);
    }
}

static void close_level(Codec *s, Coder *file) {
    if (!s->writing) return;
    int64_t all = 0;
    for (int i = 0; i < s->strips; i++) {
        Coder *c = &s->coder[i];
        make_room(c, 1);
        /* one more byte settles the range; the reader continues with zeros by itself */
        c->bytes[c->at++] = (c->low >> 24) + 1;
        while (c->at && !c->bytes[c->at - 1]) c->at--;
        all += c->at;
    }
    make_room(file, all + (int64_t)5 * s->strips);
    for (int i = 0; i < s->strips; i++) {
        int64_t n = s->coder[i].at;
        while (n > 127) {
            file->bytes[file->at++] = (n & 127) | 128;
            n >>= 7;
        }
        file->bytes[file->at++] = n;
    }
    for (int i = 0; i < s->strips; i++) {
        memcpy(file->bytes + file->at, s->coder[i].bytes, s->coder[i].at);
        file->at += s->coder[i].at;
    }
}

/* Writer: stores into `out`. Reader: reads from *in. Both end with the same picture in channel[..].points. */
static void rebuild(Codec *s, int levels, Coder *out, const uint8_t **in, const uint8_t *end) {
    int level = 0;
    do {
        open_level(s, strips_in(s->channel[0].points.height), in, end);
        for (int c = 0; c < 3 && level == 0; c++) { /* start: one average for the whole picture */
            Channel *me = &s->channel[c];
            int start = s->writing ? (int)lrintf(row(me->average[0], 0)[0]) + 128 : 0, value = 0;
            for (int i = 8; i >= 0; i--) value = value << 1 | code(s->coder, start >> i & 1, 32768);
            row(me->points, 0)[0] = value - 128;
        }
        for (int c = 0; c < 3 && level < levels; c++) refine(s, c, level);
        close_level(s, out);
    } while (++level < levels);
}


/* ==================== 7. optional last step: a promise for every pixel ==================== */

/* Store what is still wrong in the finished picture, so that no pixel value is off by more than `most`.
 * most = 0: an exact copy. */
static void repair(Codec *s, int most, const uint8_t *truth, uint8_t *shown, Coder *out, const uint8_t **in,
                   const uint8_t *end) {
    int height = s->height, width = s->width, step = 2 * most + 1;
    size_t keep = s->memory.used;
    Small size[3];
    for (int k = 0; k < 3; k++) size[k] = small(&s->memory, height, width);
    /* green first; red and blue are stored as a difference to it */
    static const int ORDER[3] = {1, 0, 2};
    open_level(s, strips_in(height), in, end);
#pragma omp parallel for num_threads(CORES) schedule(dynamic) if (s->strips > 1)
    for (int strip = 0; strip < s->strips; strip++) {
        Coder coder = s->coder[strip];
        int first = strip_start(s, strip, height), last = strip_start(s, strip + 1, height);
        Chances chance[3];
        for (int k = 0; k < 3; k++)
            for (int i = 0; i <= TOP; i++)
                for (int g = 0; g < GROUPS; g++) chance[k][i][g] = (Chance){32768, 0};
        for (int y = first; y < last; y++) {
            const uint8_t *numbers[3];
            for (int j = 0; j < 3; j++) numbers[j] = line(s->channel[0].size[j], y / 2);
            make_room(&coder, (int64_t)200 * width + 64);
            for (int x = 0; x < width; x++) {
                uint8_t *p = shown + 3 * ((int64_t)y * width + x);
                const uint8_t *t = truth ? truth + (p - shown) : NULL;
                int green = 0;
                int far = at_most(6, numbers[0][x / 2] + numbers[1][x / 2] + numbers[2][x / 2]);
                for (int k = 0; k < 3; k++) {
                    uint8_t *here = line(size[k], y) + x, *up = line(size[k], y - 1) + x;
                    int i = ORDER[k], number = 0;
                    if (t) {
                        int miss = t[i] - p[i];
                        number = (abs(miss) + most) / step;
                        if (miss < 0) number = -number;
                        number -= green;
                    }
                    int near = 2 * here[-1] + (y > first ? 2 * up[0] + up[-1] + up[1] : 0);
                    number = code_number(&coder, number, chance[k],
                                         NEAR[0][at_most(63, near)][at_most(31, k ? 2 * abs(green) : 0)] + far);
                    here[0] = at_most(255, abs(number));
                    number += green;
                    if (k == 0) green = number;
                    int value = p[i] + number * step;
                    p[i] = value < 0 ? 0 : value > 255 ? 255 : value;
                }
            }
        }
        s->coder[strip] = coder;
    }
    close_level(s, out);
    s->memory.used = keep;
}


/* ==================== 8. contrast ==================== */

/* Writer: mistakes are easy to see in calm places and hidden in busy ones. Contrast = standard deviation in 8x8 pixels. */
static void measure_contrast(Codec *s) {
    Grid bright = s->channel[0].average[s->levels];
    int wide = halved(s->width, 3);
#pragma omp parallel for num_threads(CORES) if (s->height >= MANY)
    for (int y = 0; y < s->height; y += 8)
        for (int x = 0; x < s->width; x += 8) {
            int bottom = at_most(s->height, y + 8), right = at_most(s->width, x + 8), n = (bottom - y) * (right - x);
            float sum = 0, squares = 0;
            for (int b = y; b < bottom; b++)
                for (int a = x; a < right; a++) {
                    float v = row(bright, b)[a];
                    sum += v;
                    squares += v * v;
                }
            float spread = squares / n - sum / n * (sum / n);
            s->worth[y / 8 * wide + x / 8] = WORTH * (1 + (spread > 0 ? sqrtf(spread) : 0) / CONTRAST);
        }
}


/* ==================== 9. pictures <-> files ==================== */

static void to_planes(const uint8_t *rgb, Codec *s) { /* brightness and two colours, as in JPEG */
#pragma omp parallel for num_threads(CORES) if (s->height >= MANY)
    for (int y = 0; y < s->height; y++) {
        const uint8_t *p = rgb + (int64_t)3 * y * s->width;
        float *restrict o[3];
        for (int c = 0; c < 3; c++) o[c] = row(s->channel[c].average[s->levels], y);
        float *restrict b = o[0], *restrict u = o[1], *restrict v = o[2];
        for (int x = 0; x < s->width; x++) {
            float R = p[3 * x], G = p[3 * x + 1], B = p[3 * x + 2];
            b[x] = .299f * R + .587f * G + .114f * B;
            u[x] = -.168736f * R - .331264f * G + .5f * B;
            v[x] = .5f * R - .418688f * G - .081312f * B;
        }
    }
}

static inline uint8_t pixel(float v) {
    v = v < 0 ? 0 : v;
    v = v > 255 ? 255 : v;
    return (uint8_t)(int)((v + 8388608.f) - 8388608.f); /* no decimals fit above 2^23, so this rounds */
}
static void to_picture(const Codec *s, uint8_t *rgb) {
    int width = s->channel[0].points.width;
#pragma omp parallel for num_threads(CORES) if (s->channel[0].points.height >= MANY)
    for (int y = 0; y < s->channel[0].points.height; y++) {
        const float *b = row(s->channel[0].points, y), *u = row(s->channel[1].points, y),
                    *v = row(s->channel[2].points, y);
        uint8_t *restrict p = rgb + (int64_t)3 * y * width;
        enum { PART = 64 };
        uint8_t red[PART], green[PART], blue[PART];
        for (int from = 0; from < width; from += PART, b += PART, u += PART, v += PART) {
            int n = width - from < PART ? width - from : PART;
            for (int x = 0; x < n; x++) red[x] = pixel(b[x] + 1.402f * v[x]);
            for (int x = 0; x < n; x++) green[x] = pixel(b[x] - .344136f * u[x] - .714136f * v[x]);
            for (int x = 0; x < n; x++) blue[x] = pixel(b[x] + 1.772f * u[x]);
            for (int x = 0; x < n; x++, p += 3) p[0] = red[x], p[1] = green[x], p[2] = blue[x];
        }
    }
}

/* Returns 0 if there is not enough memory. */
static int start(Codec *s, int writing, int height, int width, int q256) {
    *s = (Codec){.writing = writing, .height = height, .width = width, .q = q256 / 256.f};
    /* one square covers the whole picture */
    while ((int64_t)1 << s->levels < (height > width ? height : width)) s->levels++;
    if (s->levels < 1) s->levels = 1;
    int strips = strips_in(height);
    s->memory.size = (size_t)(height + 72) * (width + 96) * 72 + (1 << 20);
    s->memory.all = malloc(s->memory.size + (1 << 21));
    s->memory.start = (char *)(((uintptr_t)s->memory.all + (1 << 21) - 1) >> 21 << 21);
    s->coder = calloc(strips, sizeof(Coder));
    s->chances = malloc(strips * sizeof(Chances));
    s->worth = writing ? malloc((size_t)halved(height, 3) * halved(width, 3) * sizeof(float)) : NULL;
    if (!s->memory.all || !s->coder || !s->chances || (writing && !s->worth)) return 0;
#ifdef MADV_HUGEPAGE
    madvise(s->memory.start, s->memory.size, MADV_HUGEPAGE);
#endif
    for (int c = 0; c < 3; c++) {
        s->channel[c].points = grid(&s->memory, 1, 1);
        s->channel[c].empty = small(&s->memory, 1, 1);
        for (int j = 0; j < 3; j++) s->channel[c].size[j] = small(&s->memory, 1, 1);
        for (int pass = 0; pass < 5; pass++)
            for (int i = 0; i <= TOP; i++)
                for (int g = 0; g < GROUPS; g++) s->learned[c][pass][i][g] = (Chance){32768, 0};
    }
    return 1;
}
static void finish(Codec *s) {
    free(s->worth);
    for (int i = 0; s->writing && s->coder && i < strips_in(s->height); i++) free(s->coder[i].bytes);
    free(s->coder);
    free(s->chances);
    free(s->memory.all);
}

/* rgb: height x width x 3 bytes. q: rounding step of the smallest squares, smaller = better.
 * most: largest allowed error of any pixel value, 0 = exact copy, -1 = no promise.
 * shown: NULL, or room for the picture the reader will see. Returns the size of *file (free it), or -1. */
int64_t squares_encode(const uint8_t *rgb, int height, int width, double q, int most, uint8_t **file, uint8_t *shown) {
    int q256 = (int)rint(q * 256);
    Codec s;
    if (height < 1 || width < 1 || height > 65535 || width > 65535 || q256 < 64 || q256 > 65535 || most < -1 ||
        most > 100)
        return -1;
    if (!start(&s, 1, height, width, q256)) {
        finish(&s);
        return -1;
    }
    for (int c = 0; c < 3; c++)
        for (int l = 0; l <= s.levels; l++) {
            int h = halved(height, s.levels - l), w = halved(width, s.levels - l);
            s.channel[c].average[l] = grid(&s.memory, h, w);
            if (l < s.levels) s.channel[c].truth[l] = differences(&s.memory, h, w);
        }
    Coder out = {.writing = 1};
    make_room(&out, HEAD);
    uint8_t head[HEAD] = {'3', height & 255, height >> 8, width & 255, width >> 8, q256 & 255, q256 >> 8, most + 1};
    memcpy(out.bytes, head, HEAD);
    out.at = HEAD;

    to_planes(rgb, &s);
    measure_contrast(&s);
    /* bottom up */
    for (int c = 0; c < 3; c++)
        for (int l = s.levels - 1; l >= 0; l--)
            cut(s.channel[c].average[l + 1], s.channel[c].average[l], s.channel[c].truth[l]);
    /* top down */
    rebuild(&s, s.levels, &out, NULL, NULL);

    uint8_t *own = most >= 0 && !shown ? malloc((int64_t)3 * height * width) : NULL, *picture = shown ? shown : own;
    if (picture) to_picture(&s, picture);
    if (most >= 0) repair(&s, most, rgb, picture, &out, NULL, NULL);
    free(own);
    finish(&s);
    *file = out.bytes;
    return out.at;
}

/* Size of the picture in this file after `halvings` (1 = half the width and height, 2 = a quarter, ...). Returns
 * -1 if it is not such a file. */
int squares_size(const uint8_t *file, int64_t size, int halvings, int *height, int *width) {
    if (size < HEAD || file[0] != '3' || halvings < 0) return -1;
    int h = file[1] | file[2] << 8, w = file[3] | file[4] << 8, times = halvings < 16 ? halvings : 16;
    if (!h || !w || (file[5] | file[6] << 8) < 64 || file[7] > 101) return -1;
    *height = halved(h, times);
    *width = halved(w, times);
    return 0;
}

/* Fills rgb (height x width x 3 from squares_size). Returns how many bytes of the file were needed, or -1. */
int64_t squares_decode(const uint8_t *file, int64_t size, int halvings, uint8_t *rgb) {
    int h, w;
    Codec s;
    const uint8_t *in = file + HEAD, *end = file + size;
    if (squares_size(file, size, halvings, &h, &w)) return -1;
    if (!start(&s, 0, file[1] | file[2] << 8, file[3] | file[4] << 8, file[5] | file[6] << 8)) {
        finish(&s);
        return -1;
    }
    /* top down */
    rebuild(&s, s.levels - halvings, NULL, &in, end);
    to_picture(&s, rgb);
    if (halvings == 0 && file[7]) repair(&s, file[7] - 1, NULL, rgb, NULL, &in, end);
    finish(&s);
    return in - file;
}
void squares_free(void *p) { free(p); }

#ifdef PROGRAM
static int fail(const char *why) {
    fprintf(stderr, "%s\n", why);
    return 1;
}
int main(int argc, char **argv) {
    if (argc < 4)
        return fail(
            "squares encode photo.ppm photo.sqg [q] [most]   or   squares decode photo.sqg back.ppm [halvings]");
    FILE *f = fopen(argv[2], "rb");
    if (!f) return fail("cannot open the input");
    fseek(f, 0, SEEK_END);
    int64_t size = ftell(f);
    rewind(f);
    uint8_t *in = malloc(size + 1), *out;
    size = fread(in, 1, size, f);
    in[size] = 0;
    fclose(f);
    int height, width, used = 0;
    f = fopen(argv[3], "wb");
    if (!f) return fail("cannot open the output");
    if (argv[1][0] == 'e') {
        if (sscanf((char *)in, "P6 %d %d 255%n", &width, &height, &used) != 2 || !used ||
            size < used + 1 + (int64_t)3 * width * height)
            return fail("the input must be a P6 .ppm picture");
        int64_t n = squares_encode(in + used + 1, height, width, argc > 4 ? atof(argv[4]) : 6.5,
                                argc > 5 ? atoi(argv[5]) : -1, &out, NULL);
        if (n < 0) return fail("sides must be 1 to 65535, q 0.25 to 255, most -1 to 100");
        fwrite(out, 1, n, f);
    } else {
        int halvings = argc > 4 ? atoi(argv[4]) : 0;
        if (squares_size(in, size, halvings, &height, &width)) return fail("not a .sqg file");
        out = malloc((int64_t)3 * height * width);
        if (!out || squares_decode(in, size, halvings, out) < 0) return fail("not enough memory");
        fprintf(f, "P6\n%d %d\n255\n", width, height);
        fwrite(out, 3, (int64_t)height * width, f);
    }
    fclose(f);
    free(in);
    free(out);
    return 0;
}
#endif
