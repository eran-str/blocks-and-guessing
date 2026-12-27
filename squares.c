/* Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0 */
/* Image compressor: cut the picture into smaller and smaller squares, guess every cut, store only the mistakes. The method is explained
 * in README.md; squares.py is the same method in Python, and both write exactly the same files (test_squares.py checks this).
 *
 * As a library:  squares_fast.py compiles and uses it.
 * As a program:  gcc -O3 -march=native -ffp-contract=off -DPROGRAM squares.c -o squares -lm
 *                ./squares encode photo.ppm photo.sqg 11        ./squares decode photo.sqg back.ppm [halvings]
 *
 * The decoder must repeat every rounding of the encoder, because the guesses choose the probabilities. So: doubles, the same
 * order of operations as the Python version, no -ffast-math, and -ffp-contract=off (no merged multiply-add).
 */
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#define INLINE static inline __attribute__((always_inline))
enum { PLAIN = 4, FINE_STEP = 2, SIDE = 16, HEAD = 7, PAD = 2, TOP = 14, BIGGEST = 1 << 26 };
static const double COLOUR_STEP = 1.5, DROP = .35, SHIFT = .0525;

/* ---------- arithmetic coder ---------- */
typedef struct { uint32_t lo, hi, x; uint8_t *b; long n, cap; } Coder;
typedef struct { uint32_t n0, n1, p; } Cell;                   /* zeros and ones seen, and the chance of a 1 (of 65536) they give */

INLINE uint32_t next(Coder *c) { uint32_t v = c->n < c->cap ? c->b[c->n] : 0; c->n++; return v; }
static void room(Coder *c, long more) { if (c->n + more > c->cap) c->b = realloc(c->b, c->cap = 2 * c->cap + more); }
INLINE int bit(Coder *c, int dec, int v, uint32_t p1) {
    uint32_t mid = c->lo + (uint32_t)(((uint64_t)(c->hi - c->lo) * p1) >> 16);
    if (dec) v = c->x <= mid;
    c->hi = v ? mid : c->hi; c->lo = v ? c->lo : mid + 1;
    while (!((c->lo ^ c->hi) >> 24)) {
        if (dec) c->x = c->x << 8 | next(c); else c->b[c->n++] = c->hi >> 24;
        c->lo <<= 8; c->hi = c->hi << 8 | 255; }
    return v; }
INLINE int count_bit(Coder *c, int dec, int v, Cell *n) {
    v = bit(c, dec, v, n->p);
    if (v) n->n1++; else n->n0++;
    uint32_t p = (uint32_t)((2.0 * n->n1 + 1) / (2.0 * (n->n0 + n->n1) + 2) * 65536);
    n->p = p < 2 ? 2 : p > 65534 ? 65534 : p;
    return v; }
INLINE long raw(Coder *c, int dec, long v, int bits) { long r = 0; while (bits--) r = r << 1 | bit(c, dec, v >> bits & 1, 32768); return r; }
INLINE long golomb(Coder *c, int dec, long v, int s) {         /* v >= 0 */
    long u = (v >> s) + 1; int k = 0, i = 0;
    if (!dec) while (u >> (k + 1)) k++;
    while (i < 40 && bit(c, dec, i < k, 32768)) i++;           /* 40: only a broken file gets there */
    long r = 1L << i | raw(c, dec, u & ((1L << i) - 1), i);
    r = (r - 1) << s | raw(c, dec, v & ((1L << s) - 1), s);
    return r < BIGGEST ? r : BIGGEST; }

/* The writer may choose a smaller number than the nearest one when that saves more bits than it costs in error. */
static int cheapest(double x, double shift, double worth, const Cell (*n)[63], int ctx) {
    double a = fabs(x), bits = 0, best = 1e300; int top = (int)(a + .5 + shift), pick = 0;
    if (top > TOP || top == 0) return top;
    for (int v = 0; v <= top; v++) {
        const Cell *q = &n[v < TOP ? v : TOP - 1][ctx];
        double p = (2.0 * q->n1 + 1) / (2.0 * (q->n0 + q->n1) + 2);
        double d = a - (v ? v - shift : 0), cost = d * d + worth * (bits + (v < TOP ? -log2(1 - p) : 0) + (v > 0));
        if (cost < best) { best = cost; pick = v; }
        bits -= log2(p); }
    return pick; }

/* ---------- memory: large pieces cut from few big blocks and used again, because fresh memory cost a quarter of the time ---------- */
enum { HUGE_PAGE = 1 << 21, PIECES = 64 };
typedef struct Block { struct Block *before; } Block;
typedef struct { Block *last; char *at, *end; struct { void *p; size_t n; } idle[PIECES]; int idles; } Memory;
static void *take(Memory *m, size_t n) {
    n = (n + 64 + 63) & ~(size_t)63;                           /* the first 64 bytes keep the size */
    for (int i = 0; i < m->idles; i++) if (m->idle[i].n >= n && m->idle[i].n <= 2 * n) { void *p = m->idle[i].p; m->idle[i] = m->idle[--m->idles]; return p; }
    if ((size_t)(m->end - m->at) < n || !m->last) {
        size_t all = (n + 64 > 16u * HUGE_PAGE ? n + 64 + HUGE_PAGE - 1 : 16u * HUGE_PAGE) & ~(size_t)(HUGE_PAGE - 1);
        Block *b = aligned_alloc(HUGE_PAGE, all); if (!b) { fprintf(stderr, "squares: out of memory\n"); abort(); }
#ifdef MADV_HUGEPAGE
        madvise(b, all, MADV_HUGEPAGE);
#endif
        b->before = m->last; m->last = b; m->at = (char *)b + 64; m->end = (char *)b + all; }
    char *p = m->at; m->at += n; *(size_t *)p = n; return p + 64; }
static void give(Memory *m, void *p) { if (p && m->idles < PIECES) { m->idle[m->idles].p = p; m->idle[m->idles++].n = *(size_t *)((char *)p - 64); } }
static void give_all(Memory *m) { while (m->last) { Block *b = m->last; m->last = b->before; free(b); } }

/* ---------- pictures with a border ---------- */
typedef struct { double *m, *p; long s; int h, w; } Plane;     /* p = first visible value, s = values from row to row */
typedef struct { int32_t *m, *p; long s; int h, w; } Whole;
static Plane plane(Memory *M, int h, int w) { Plane a = {NULL, NULL, w + 2 * PAD, h, w}; a.m = take(M, sizeof(double) * a.s * (h + 2 * PAD)); a.p = a.m + PAD * a.s + PAD; return a; }
static Whole whole(Memory *M, int h, int w) { Whole a = {NULL, NULL, w + 2 * PAD, h, w}; size_t n = sizeof(int32_t) * a.s * (h + 2 * PAD); a.m = memset(take(M, n), 0, n); a.p = a.m + PAD * a.s + PAD; return a; }
static double *row(Plane a, int y) { return a.p + y * a.s; }
static int32_t *line(Whole a, int y) { return a.p + y * a.s; }
static void repeat_edges(Plane a) {
    for (int y = 0; y < a.h; y++) { double *r = row(a, y); r[-2] = r[-1] = r[0]; r[a.w] = r[a.w + 1] = r[a.w - 1]; }
    for (int i = 1; i <= PAD; i++) {
        memcpy(row(a, -i) - PAD, row(a, 0) - PAD, a.s * sizeof(double));
        memcpy(row(a, a.h - 1 + i) - PAD, row(a, a.h - 1) - PAD, a.s * sizeof(double)); } }

/* ---------- guesses ---------- */
static const double W0 = -.0234375, W1 = .2265625, W2 = .8671875, W3 = -.0703125;

/* Smooth enlargement of `rec`, directly as the three half differences of every block. */
static void cubic_guess(Plane rec, Plane *out, double *work) {
    int w = rec.w; double *restrict E = work + PAD, *restrict O = E + rec.s;
    for (int y = 0; y < rec.h; y++) {
        const double *a = row(rec, y - 2), *b = row(rec, y - 1), *c = row(rec, y), *d = row(rec, y + 1), *e = row(rec, y + 2);
        for (int x = -PAD; x < w + PAD; x++) {
            E[x] = W0 * a[x] + W1 * b[x] + W2 * c[x] + W3 * d[x];
            O[x] = W0 * e[x] + W1 * d[x] + W2 * c[x] + W3 * b[x]; }
        double *restrict h0 = row(out[0], y), *restrict h1 = row(out[1], y), *restrict h2 = row(out[2], y);
        for (int x = 0; x < w; x++) {
            double p = W0 * E[x-2] + W1 * E[x-1] + W2 * E[x] + W3 * E[x+1], q = W0 * E[x+2] + W1 * E[x+1] + W2 * E[x] + W3 * E[x-1];
            double r = W0 * O[x-2] + W1 * O[x-1] + W2 * O[x] + W3 * O[x+1], s = W0 * O[x+2] + W1 * O[x+1] + W2 * O[x] + W3 * O[x-1];
            h0[x] = (p + q - r - s) / 4; h1[x] = (p - q + r - s) / 4; h2[x] = (p - q - r + s) / 4; } } }

/* Adds to the guess: brightness correction x how colour followed brightness in the 3x3 points around. */
static void follow_brightness(Plane bright, Plane rec, const Plane *extra, Plane *guess, double *work) {
    int w = rec.w; double *restrict V = work;                  /* 4 running sums per column: y*rec, y, rec, y*y */
    double *restrict F = V + 4 * w, *restrict ratio = F + 4 * w;
    memset(V, 0, 4 * w * sizeof(double));
    for (int y = 0; y < rec.h; y++) {
        for (int i = y ? 1 : -1; i <= 1; i++) {
            const double *a = row(bright, y + i), *b = row(rec, y + i);
            if (y) {
                const double *a2 = row(bright, y - 2), *b2 = row(rec, y - 2);
                for (int x = 0; x < w; x++) {
                    V[4*x] += a[x] * b[x] - a2[x] * b2[x]; V[4*x+1] += a[x] - a2[x];
                    V[4*x+2] += b[x] - b2[x]; V[4*x+3] += a[x] * a[x] - a2[x] * a2[x]; }
            } else for (int x = 0; x < w; x++) { V[4*x] += a[x] * b[x]; V[4*x+1] += a[x]; V[4*x+2] += b[x]; V[4*x+3] += a[x] * a[x]; } }
        for (int x = 0; x < 4 * w; x++) F[x] = V[x] / 3;
        double t[4], f[4]; int one = w > 1 ? 4 : 0;
        for (int i = 0; i < 4; i++) t[i] = F[i] + F[i] + F[one + i];
        for (int x = 0; x < w; x++) {
            if (x) {
                const double *in = F + 4 * (x + 1 < w ? x + 1 : w - 1), *old = F + 4 * (x > 1 ? x - 2 : 0);
                for (int i = 0; i < 4; i++) t[i] += in[i] - old[i]; }
            for (int i = 0; i < 4; i++) f[i] = t[i] / 3;
            double r = (f[0] - f[1] * f[2]) / (f[3] - f[1] * f[1] + 20);
            ratio[x] = r < -1.5 ? -1.5 : r > 1.5 ? 1.5 : r; }
        for (int j = 0; j < 3; j++) {
            double *restrict g = row(guess[j], y); const double *restrict e = row(extra[j], y);
            for (int x = 0; x < w; x++) g[x] = g[x] + ratio[x] * e[x]; } } }

/* Blocks whose 4 neighbours are finished: trust the direction in which the picture changes least. */
static void side_guess(Plane rec, Plane H, Plane cubic, int j, int y, double *restrict g) {
    int w = rec.w; const double *m = row(rec, y), *u = row(rec, y - 1), *d = row(rec, y + 1), *C = row(cubic, y);
    const double *h = row(H, y), *hu = row(H, y - 1), *hd = row(H, y + 1);
    if (y == 0 || y == rec.h - 1) { memcpy(g, C, w * sizeof(double)); return; }
    if (j == 0) for (int x = 1; x < w - 1; x++) {
        double along = (h[x-1] + h[x+1]) / 2, across = ((u[x] - hu[x]) - (d[x] + hd[x])) / 6;
        double side = fabs(m[x-1] - m[x]) + fabs(m[x+1] - m[x]) + 1, down = fabs(u[x] - m[x]) + fabs(d[x] - m[x]) + 1;
        g[x] = (along * down + across * side) / (side + down);
    } else for (int x = 1; x < w - 1; x++) {
        double along = (hu[x] + hd[x]) / 2, across = ((m[x-1] - h[x-1]) - (m[x+1] + h[x+1])) / 6;
        double side = fabs(u[x] - m[x]) + fabs(d[x] - m[x]) + 1, down = fabs(m[x-1] - m[x]) + fabs(m[x+1] - m[x]) + 1;
        g[x] = (along * down + across * side) / (side + down); }
    g[0] = C[0]; g[w - 1] = C[w - 1]; }

static void diagonal_guess(Plane h0, Plane h1, int y, double *restrict g) {
    const double *a = row(h0, y), *u = row(h1, y - 1), *d = row(h1, y + 1);
    for (int x = 0; x < h0.w; x++) g[x] = .1484375 * (a[x-1] - a[x+1] + u[x] - d[x]) / 2; }

/* ---------- stored numbers ---------- */
/* Which of the 63 sets of counts: finished numbers around (sum `num` of weights `den`) and near2 = 2 x the hint from the other directions. */
static uint8_t CONTEXT[13][32][32];
static void __attribute__((constructor)) fill_contexts(void) {
    static const double T1[] = {.5, 1.2, 2.2, 3.2, 4.7, 6.7, 9.7, 15};
    for (int den = 0; den < 13; den++) for (int num = 0; num < 32; num++) for (int near2 = 0; near2 < 32; near2++) {
        double v = 6.0 * num / (den ? den : 1) + near2 * .5; int i = 0;
        while (i < 8 && v > T1[i]) i++;
        CONTEXT[den][num][near2] = i * 7; } }                  /* 31 already lies above the last limit, so larger values are cut to 31 */
INLINE int cut(int v) { return v < 31 ? v : 31; }

/* Blocks from..to of one row. mode 0: every block; 1 and 2: first and second half of the checkerboard. a = absolute stored numbers, wanted = value in steps (writer). */
INLINE void numbers_row(Coder *coder, int dec, int mode, Cell (*seen)[63], int32_t *restrict k, Whole A, int y, int from, int to,
                        const uint8_t *restrict near2, const uint8_t *restrict far, const double *restrict wanted, double shift, double worth) {
    Coder c = *coder; int32_t *a = line(A, y); const int32_t *u = line(A, y - 1), *d = line(A, y + 1);
    int up = y > 0, below = y < A.h - 1, w = A.w;
    int inside = mode == 0 ? 2 + 4 * up : mode == 1 ? 2 * up : 4 + 4 * up + 2 * below;      /* weights away from the left and right edge */
    for (int x = from + (mode ? (y + mode - 1) & 1 : 0); x < to; x += mode ? 2 : 1) {
        int num, den = inside;
        if (mode == 0) { num = 2 * (u[x] + a[x-1]) + u[x-1] + u[x+1]; if (x == 0) den -= 2 + up; if (x == w - 1) den -= up; }
        else if (mode == 1) { num = u[x-1] + u[x+1]; if (x == 0) den -= up; if (x == w - 1) den -= up; }
        else { num = 2 * (u[x] + d[x] + a[x-1] + a[x+1]) + u[x-1] + u[x+1]; if (x == 0) den -= 2 + up; if (x == w - 1) den -= 2 + up; }
        int ctx = CONTEXT[den][cut(num)][near2[x]] + far[x], v = 0, n = 0, minus = 0;
        if (!dec) {
            v = worth > 0 ? cheapest(wanted[x], shift, worth, seen, ctx) : abs(k[x]);
            minus = worth > 0 ? wanted[x] < 0 : k[x] < 0; }
        while (n < TOP && count_bit(&c, dec, v > n, &seen[n][ctx])) n++;
        if (n == TOP) n += golomb(&c, dec, v - TOP, 0);
        if (n) minus = bit(&c, dec, minus, 32768);
        a[x] = n; k[x] = minus ? -n : n; }
    *coder = c; }
#define ROW(name, dec, mode) static __attribute__((noinline)) void name(Coder *c, Cell (*s)[63], int32_t *k, Whole A, int y, int from, int to, const uint8_t *n, const uint8_t *f, \
    const double *t, double shift, double worth) { numbers_row(c, dec, mode, s, k, A, y, from, to, n, f, t, shift, worth); }
ROW(write0, 0, 0) ROW(write1, 0, 1) ROW(write2, 0, 2) ROW(read0, 1, 0) ROW(read1, 1, 1) ROW(read2, 1, 2)
static void (*const ROWS[2][3])(Coder *, Cell (*)[63], int32_t *, Whole, int, int, int, const uint8_t *, const uint8_t *, const double *, double, double) =
    {{write0, write1, write2}, {read0, read1, read2}};

/* ---------- the levels ---------- */
typedef struct { Plane rec; Whole size[3]; double **pyramid; } Channel;
typedef struct { int32_t *k; uint8_t *near2, *far; int h, w, tall, wide, parts; } Kept;    /* what the writer chose, with the hints for coding it */
typedef struct { Memory memory; Coder c; int dec, height, width, levels; double q, worth; Channel ch[3]; Plane bright, extra[3]; Whole bright_size[3]; Whole marks[3]; Cell mark_cells[24]; Kept kept[20][3][3]; long start; Coder at_start; } Codec;
static int up2(int n, int by) { return (int)(((long)n + (1L << by) - 1) >> by); }
static int grid(int n, const Codec *s, int l) { return up2(n, s->levels - l); }

/* One mark per square of SIDE x SIDE blocks: 1 = all numbers of the three directions are zero. kept = the writer's numbers, NULL to read. */
static void code_marks(Codec *s, int ci, int h, int w, const Kept *kept) {
    Whole new = whole(&s->memory, (h + SIDE - 1) / SIDE, (w + SIDE - 1) / SIDE), old = s->marks[ci];
    if (kept) room(&s->c, 4L * new.h * new.w + 64);
    for (int y = 0; y < new.h; y++) for (int x = 0; x < new.w; x++) {
        int32_t *m = line(new, y) + x; int empty = 1;
        for (int j = 0; kept && j < 3; j++) for (int b = y * SIDE; empty && b < kept[j].tall && b < (y + 1) * SIDE; b++)
            for (int a = x * SIDE; a < kept[j].wide && a < (x + 1) * SIDE; a++) if (kept[j].k[(long)b * w + a]) empty = 0;
        int context = m[-1] + 2 * m[-new.s] + 4 * (old.m ? line(old, y >> 1)[x >> 1] : 0) + (ci ? 8 + 8 * line(s->marks[0], y)[x] : 0);
        *m = count_bit(&s->c, !kept, empty, &s->mark_cells[context]); }
    give(&s->memory, old.m); s->marks[ci] = new; }
/* Next run of blocks outside marked squares, from `from` on. Returns its end; *begin = its start. */
static int next_run(const int32_t *mark, int from, int wide, int *begin) {
    while (from < wide && mark[from / SIDE]) from += SIDE;
    *begin = from; while (from < wide && !mark[from / SIDE]) from += SIDE;
    return from < wide ? from : wide; }

static void level(Codec *s, int ci, int l) {
    Memory *M = &s->memory; Channel *ch = &s->ch[ci]; Plane rec = ch->rec, cubic[3], H[3]; Whole size[3];
    int h = rec.h, w = rec.w, rows = grid(s->height, s, l + 1), columns = grid(s->width, s, l + 1);
    double step = s->q / (double)(1L << (s->levels - 1 - l)); int fine = step >= FINE_STEP, split = l >= PLAIN && !ci, plain = l < PLAIN;
    if (ci) step *= COLOUR_STEP;
    double shift = fine ? SHIFT : 0, drop = fine ? DROP : .5;
    double *work = malloc(sizeof(double) * (12L * w + 64)), *line_of = malloc(sizeof(double) * 3L * (w + 8)), *g = line_of, *wanted = g + w + 8, *t = wanted + w + 8;
    int32_t *k = malloc(sizeof(int32_t) * (w + 8L)); uint8_t *near2 = malloc(2L * (w + 8)), *far = near2 + w + 8;
    int32_t *all = plain ? malloc(sizeof(int32_t) * (long)h * w) : NULL; Cell (*seen)[63] = malloc(sizeof(Cell) * TOP * 63);
    for (int j = 0; j < 3; j++) { cubic[j] = plane(M, h, w); H[j] = plane(M, h, w); size[j] = whole(M, h, w); }
    repeat_edges(rec);
    cubic_guess(rec, cubic, work);
    if (ci) follow_brightness(s->bright, rec, s->extra, cubic, work);
    if (!plain && s->dec) code_marks(s, ci, h, w, NULL);
    if (!plain && !s->dec && !s->start) { s->start = 1; s->at_start = s->c; }    /* the marks will be written from here on */
    const double *truth = ch->pyramid ? ch->pyramid[l + 1] : NULL;
    for (int j = 0; j < 3; j++) {
        int tall = j != 1 ? rows / 2 : h, wide = j != 0 ? columns / 2 : w, parts = split && j < 2 ? 2 : 1;
        memset(H[j].m, 0, sizeof(double) * H[j].s * (h + 2 * PAD));
        Kept *kept = !plain && !s->dec ? &s->kept[l][ci][j] : NULL; long cells = (long)h * w;
        if (kept) *kept = (Kept){calloc(cells, sizeof(int32_t)), malloc(cells), malloc((size_t)cells * parts), h, w, tall, wide, parts};
        if (split && j == 2) { repeat_edges(H[0]); repeat_edges(H[1]); }
        for (int part = 0; part < parts; part++) {
            for (int i = 0; i < TOP; i++) for (int n = 0; n < 63; n++) seen[i][n] = (Cell){0, 0, 32768};
            double total = 0;
            for (int y = 0; y < tall; y++) {
                const double *guess = g;
                if (part) side_guess(rec, H[j], cubic[j], j, y, g);
                else if (split && j == 2) diagonal_guess(H[0], H[1], y, g);
                else guess = row(cubic[j], y);
                int32_t *kk = plain ? all + (long)y * wide : k;
                if (truth) {                                   /* half difference of the real picture minus the guess, in steps */
                    const double *a = truth + (long)2 * y * columns, *b = 2 * y + 1 < rows ? a + columns : a;
                    for (int x = 0; x < wide; x++) {
                        int o = 2 * x + 1 < columns ? 2 * x + 1 : 2 * x; double p = a[2*x], q = a[o], r = b[2*x], v = b[o];
                        t[x] = (j == 0 ? p + q - r - v : j == 1 ? p - q + r - v : p - q - r + v) / 4; }
                    for (int x = 0; x < wide; x++) wanted[x] = (t[x] - guess[x]) / step;
                    if (plain || s->worth <= 0) for (int x = 0; x < wide; x++) {
                        int32_t v = (int32_t)(fabs(wanted[x]) + drop); kk[x] = wanted[x] < 0 ? -v : v; total += v; } }
                if (plain) continue;
                const int32_t *up[3], *b = ci ? line(s->bright_size[j], y) : NULL, *mark = s->dec ? line(s->marks[ci], y / SIDE) : NULL;
                for (int i = 0; i < 3; i++) up[i] = line(ch->size[i], y >> 1);
                if (s->dec) memset(k, 0, sizeof(int32_t) * wide); else room(&s->c, 80L * wide + 64);
                for (int from = 0, to; from < wide; from = to) {
                    if (mark) to = next_run(mark, from, wide, &from); else to = wide;
                    if (from >= to) break;
                    for (int x = from / 2; x < (to + 1) / 2; x++) work[x] = up[j][x] + .3 * (double)(up[0][x] + up[1][x] + up[2][x]);
                    for (int x = from; x < to; x++) t[x] = work[x >> 1];
                    if (ci) for (int x = from; x < to; x++) t[x] = t[x] + 1.5 * fabs(guess[x]) / step + .7 * b[x];
                    else for (int x = from; x < to; x++) t[x] = t[x] + 1.5 * fabs(guess[x]) / step;
                    for (int x = from; x < to; x++) far[x] = (t[x] > .15) + (t[x] > .4) + (t[x] > .8) + (t[x] > 1.4) + (t[x] > 2.4) + (t[x] > 4.5);
                    int32_t *n2 = (int32_t *)work; memset(n2 + from, 0, sizeof(int32_t) * (to - from));
                    for (int i = 0; i < j; i++) {
                        const int32_t *m = line(size[i], y), *u = line(size[i], y - 1), *d = line(size[i], y + 1);
                        for (int x = from; x < to; x++) n2[x] += 2 * m[x] + u[x] + m[x-1] + m[x+1] + d[x]; }
                    for (int x = from; x < to; x++) near2[x] = cut(n2[x]);
                    ROWS[s->dec][parts == 2 ? part + 1 : 0](&s->c, seen, k, size[j], y, from, to, near2, far, wanted, shift, s->worth); }
                if (kept) {
                    long at = (long)y * w; memcpy(kept->near2 + at, near2, wide); memcpy(kept->far + part * cells + at, far, wide);
                    for (int x = parts == 2 ? (y + part) & 1 : 0; x < wide; x += parts) kept->k[at + x] = k[x]; }
                double *restrict o = row(H[j], y); const int32_t *restrict a = line(size[j], y);
                if (parts == 1) for (int x = 0; x < wide; x++) { double v = (a[x] - shift) * step; o[x] = guess[x] + (k[x] > 0 ? v : k[x] < 0 ? -v : 0); }
                else for (int x = (y + part) & 1; x < wide; x += 2) { double v = (a[x] - shift) * step; o[x] = guess[x] + (k[x] > 0 ? v : k[x] < 0 ? -v : 0); } }
            if (!plain) continue;
            /* large blocks: few numbers, simple codes */
            int rice = 0; long n = (long)tall * wide;
            if (truth) { rice = (int)(log2(total / ((double)h * w) + 1e-9) + .5); if (rice < 0) rice = 0; }
            if (!s->dec) room(&s->c, 32 * n + 64);
            rice = raw(&s->c, s->dec, rice, 4);
            for (long i = 0; i < n; i++) {
                long v = golomb(&s->c, s->dec, labs(all[i]), rice); int minus = v ? raw(&s->c, s->dec, all[i] < 0, 1) : 0; int y = i / wide, x = i % wide;
                line(size[j], y)[x] = v; double d = (v - shift) * step; row(H[j], y)[x] = row(cubic[j], y)[x] + (v ? minus ? -d : d : 0); } } }
    /* join: four new points per block, cut to the visible size */
    Plane new = plane(M, rows, columns);
    for (int y = 0; y < h; y++) {
        const double *restrict m = row(rec, y), *restrict a = row(H[0], y), *restrict b = row(H[1], y), *restrict c = row(H[2], y);
        double *restrict o = row(new, 2 * y), *restrict p = row(new, 2 * y + 1);   /* a cut-off last row or column falls into the border */
        for (int x = 0; x < w; x++) {
            o[2*x] = m[x] + a[x] + b[x] + c[x]; o[2*x+1] = m[x] + a[x] - b[x] - c[x];
            p[2*x] = m[x] - a[x] + b[x] - c[x]; p[2*x+1] = m[x] - a[x] - b[x] + c[x]; } }
    if (!ci) {                                                 /* the two colours of this level follow the brightness */
        give(M, s->bright.m); s->bright = rec;
        for (int j = 0; j < 3; j++) {
            for (int y = 0; y < h; y++) { double *restrict a = row(H[j], y); const double *restrict b = row(cubic[j], y); for (int x = 0; x < w; x++) a[x] -= b[x]; }
            give(M, s->extra[j].m); s->extra[j] = H[j]; s->bright_size[j] = size[j]; }
    } else { give(M, rec.m); for (int j = 0; j < 3; j++) give(M, H[j].m); }
    for (int j = 0; j < 3; j++) { give(M, cubic[j].m); give(M, ch->size[j].m); ch->size[j] = size[j]; }
    ch->rec = new; free(work); free(line_of); free(k); free(near2); free(all); free(seen); }

/* The writer again, from the first level with marks on: everything is chosen, only the coding remains. */
static void write_with_marks(Codec *s) {
    uint8_t *b = s->c.b; long cap = s->c.cap; s->c = s->at_start; s->c.b = b; s->c.cap = cap;
    Cell (*seen)[63] = malloc(sizeof(Cell) * TOP * 63);
    for (int l = PLAIN; l < s->levels; l++) for (int c = 0; c < 3; c++) {
        Kept *kept = s->kept[l][c]; code_marks(s, c, kept->h, kept->w, kept);
        for (int j = 0; j < 3; j++) {
            Kept q = kept[j]; Whole size = whole(&s->memory, q.h, q.w);
            for (int part = 0; part < q.parts; part++) {
                for (int i = 0; i < TOP; i++) for (int n = 0; n < 63; n++) seen[i][n] = (Cell){0, 0, 32768};
                for (int y = 0; y < q.tall; y++) {
                    long at = (long)y * q.w; const int32_t *mark = line(s->marks[c], y / SIDE); room(&s->c, 80L * q.wide + 64);
                    for (int from = 0, to; from < q.wide; from = to) {
                        to = next_run(mark, from, q.wide, &from); if (from >= to) break;
                        ROWS[0][q.parts == 2 ? part + 1 : 0](&s->c, seen, q.k + at, size, y, from, to, q.near2 + at, q.far + part * (long)q.h * q.w + at, NULL, 0, 0); } } }
            give(&s->memory, size.m); } }
    free(seen); }

static void run(Codec *s, int height, int width, double q, int smaller) {
    s->height = height; s->width = width; s->q = q; s->levels = 5; s->c.hi = 0xffffffffu;
    while ((1L << s->levels) < (height > width ? height : width)) s->levels++;
    if (smaller > s->levels) smaller = s->levels;
    for (int i = 0; i < 24; i++) s->mark_cells[i] = (Cell){0, 0, 32768};
    if (s->dec) for (int i = 0; i < 4; i++) s->c.x = s->c.x << 8 | next(&s->c); else room(&s->c, 1 << 16);
    for (int c = 0; c < 3; c++) {                              /* one starting average for the whole picture */
        s->ch[c].rec = plane(&s->memory, 1, 1); for (int j = 0; j < 3; j++) s->ch[c].size[j] = whole(&s->memory, 1, 1);
        double v = s->dec ? 0 : rint(s->ch[c].pyramid[0][0]);
        *s->ch[c].rec.p = raw(&s->c, s->dec, (long)(v < -128 ? -128 : v > 255 ? 255 : v) + 128, 9) - 128; }
    for (int l = 0; l < s->levels - smaller; l++) for (int c = 0; c < 3; c++) level(s, c, l);
    if (!s->dec) write_with_marks(s); }

INLINE uint8_t byte(double v) { return (uint8_t)(int)rint(v < 0 ? 0 : v > 255 ? 255 : v); }
static void to_picture(const Codec *s, uint8_t *restrict rgb) {
    int w = s->ch[0].rec.w;
    for (int y = 0; y < s->ch[0].rec.h; y++, rgb += 3L * w) {
        const double *restrict a = row(s->ch[0].rec, y), *restrict b = row(s->ch[1].rec, y), *restrict c = row(s->ch[2].rec, y);
        for (int x = 0; x < w; x++) {
            rgb[3*x]   = byte(0.9999999999999999 * a[x] - 1.2188941886925875e-06 * b[x] + 1.4019995886573404 * c[x]);
            rgb[3*x+1] = byte(0.9999999999999999 * a[x] - 0.34413567816533663 * b[x] - 0.7141361555818124 * c[x]);
            rgb[3*x+2] = byte(0.9999999999999998 * a[x] + 1.7720000660738162 * b[x] + 4.0629806304661396e-07 * c[x]); } } }
static void clear(Codec *s) {
    for (int c = 0; c < 3; c++) if (s->ch[c].pyramid) { for (int l = 0; l <= s->levels; l++) free(s->ch[c].pyramid[l]); free(s->ch[c].pyramid); }
    for (int l = 0; l < 20; l++) for (int c = 0; c < 3; c++) for (int j = 0; j < 3; j++) { Kept *q = &s->kept[l][c][j]; free(q->k); free(q->near2); free(q->far); }
    give_all(&s->memory); free(s->c.b); }

/* ---------- used from outside ---------- */
void squares_free(void *p) { free(p); }

/* rgb: height x width x 3 bytes. Returns the number of bytes in *file (free with squares_free), or -1. back, if not NULL: the picture the reader will show. */
long squares_encode(const uint8_t *rgb, int height, int width, double q, double worth, uint8_t **file, uint8_t *back) {
    double q16 = rint(q * 256);
    if (height < 1 || width < 1 || height > 65535 || width > 65535 || !(q16 >= 64 && q16 <= 65535)) return -1;
    static const double YCC[3][3] = {{.299, .587, .114}, {-.168736, -.331264, .5}, {.5, -.418688, -.081312}};
    Codec s = {0}; int levels = 5; s.worth = worth; while ((1L << levels) < (height > width ? height : width)) levels++;
    for (int c = 0; c < 3; c++) {
        double **P = s.ch[c].pyramid = malloc(sizeof(double *) * (levels + 1)), *top = P[levels] = malloc(sizeof(double) * height * width);
        for (long i = 0; i < (long)height * width; i++) top[i] = YCC[c][0] * rgb[3*i] + YCC[c][1] * rgb[3*i+1] + YCC[c][2] * rgb[3*i+2];
        for (int l = levels - 1; l >= 0; l--) {
            int H = up2(height, levels - l - 1), W = up2(width, levels - l - 1), h = (H + 1) / 2, w = (W + 1) / 2; double *o = P[l] = malloc(sizeof(double) * h * w);
            for (int y = 0; y < h; y++) {
                const double *a = P[l + 1] + (long)2 * y * W, *b = 2 * y + 1 < H ? a + W : a;
                for (int x = 0; x < w; x++) { int e = 2 * x + 1 < W ? 2 * x + 1 : 2 * x; o[(long)y * w + x] = (a[2*x] + a[e] + b[2*x] + b[e]) / 4; } } } }
    run(&s, height, width, q16 / 256, 0);
    room(&s.c, 8); s.c.b[s.c.n++] = (s.c.lo >> 24) + 1; while (s.c.n && !s.c.b[s.c.n - 1]) s.c.n--;
    uint8_t *f = *file = malloc(s.c.n + HEAD); int head[3] = {height, width, (int)q16};
    f[0] = 'S'; for (int i = 0; i < 3; i++) { f[2*i+1] = head[i] & 255; f[2*i+2] = head[i] >> 8; }
    memcpy(f + HEAD, s.c.b, s.c.n); long n = s.c.n + HEAD;
    if (back) to_picture(&s, back);
    clear(&s); return n; }

/* Size of the picture in this file after `smaller` halvings. Returns 0, or -1 for a file that cannot be read. */
int squares_size(const uint8_t *file, long n, int smaller, int *height, int *width) {
    if (n < HEAD || smaller < 0 || file[0] != 'S') return -1;
    int h = file[1] | file[2] << 8, w = file[3] | file[4] << 8; if (!h || !w || !(file[5] | file[6])) return -1;
    if (smaller > 16) smaller = 16;
    *height = up2(h, smaller); *width = up2(w, smaller); return 0; }

/* Fills rgb (height x width x 3 from squares_size). Returns how many bytes of the file were needed, or -1. */
long squares_decode(const uint8_t *file, long n, int smaller, uint8_t *rgb) {
    int h, w; if (squares_size(file, n, smaller, &h, &w)) return -1;
    Codec s = {0}; s.dec = 1; s.c.cap = n - HEAD; s.c.b = malloc(n); memcpy(s.c.b, file + HEAD, n - HEAD);
    run(&s, file[1] | file[2] << 8, file[3] | file[4] << 8, (file[5] | file[6] << 8) / 256., smaller);
    to_picture(&s, rgb); long used = s.c.n + HEAD; clear(&s); return used < n ? used : n; }

#ifdef PROGRAM
static int fail(const char *why) { fprintf(stderr, "%s\n", why); return 1; }
int main(int argc, char **argv) {
    if (argc < 4 || (strcmp(argv[1], "encode") && strcmp(argv[1], "decode"))) return fail("encode photo.ppm photo.sqg [q]   or   decode photo.sqg back.ppm [halvings]");
    FILE *in = fopen(argv[2], "rb"); if (!in) return fail("cannot open the source");
    int h, w, most; uint8_t *file = NULL, *rgb; long n;
    if (argv[1][0] == 'e') {
        if (fscanf(in, "P6 %d %d %d", &w, &h, &most) != 3 || most != 255 || w < 1 || h < 1 || w > 65535 || h > 65535) return fail("the source must be a P6 .ppm picture without comments");
        fgetc(in); rgb = malloc(3L * h * w); if (fread(rgb, 3, (long)h * w, in) != (size_t)h * w) return fail("the source is cut off");
        n = squares_encode(rgb, h, w, argc > 4 ? atof(argv[4]) : 11, .06, &file, NULL); if (n < 0) return fail("q must be between 0.25 and 255");
        FILE *out = fopen(argv[3], "wb"); if (!out || fwrite(file, 1, n, out) != (size_t)n || fclose(out)) return fail("cannot write the target");
        printf("%.2f KB\n", n / 1024.);
    } else {
        fseek(in, 0, SEEK_END); n = ftell(in); rewind(in); file = malloc(n + 1); if (fread(file, 1, n, in) != (size_t)n) return fail("cannot read the source");
        int smaller = argc > 4 ? atoi(argv[4]) : 0; if (squares_size(file, n, smaller, &h, &w)) return fail("not a file of this kind");
        rgb = malloc(3L * h * w); squares_decode(file, n, smaller, rgb);
        FILE *out = fopen(argv[3], "wb"); if (!out) return fail("cannot write the target");
        fprintf(out, "P6\n%d %d\n255\n", w, h); if (fwrite(rgb, 3, (long)h * w, out) != (size_t)h * w || fclose(out)) return fail("cannot write the target"); }
    free(file); free(rgb); fclose(in); return 0; }
#endif
