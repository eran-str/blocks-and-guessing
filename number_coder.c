/* Copyright 2026 eran-str. SPDX-License-Identifier: Apache-2.0 */
/* Writes and reads the whole numbers of squares.py as bytes: a binary arithmetic coder with counted probabilities. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint32_t lo, hi, x; uint8_t *b; long n, cap; int dec; } C;
static int next(C *c) { return c->n < c->cap ? c->b[c->n++] : (c->n++, 0); }
C *coder_new(uint8_t *data, long n) {              /* data = NULL: write */
    C *c = calloc(1, sizeof(C)); c->hi = 0xffffffffu; c->dec = data != NULL;
    if (data) { c->b = malloc(n + 1); memcpy(c->b, data, n); c->cap = n; for (int i = 0; i < 4; i++) c->x = c->x << 8 | next(c); }
    else { c->cap = 1 << 16; c->b = malloc(c->cap); }
    return c; }
static void put(C *c, uint8_t v) { if (c->n == c->cap) c->b = realloc(c->b, c->cap *= 2); c->b[c->n++] = v; }
long coder_end(C *c) { if (!c->dec) { put(c, (c->lo >> 24) + 1); while (c->n && !c->b[c->n - 1]) c->n--; } return c->n; }
uint8_t *coder_bytes(C *c) { return c->b; }
void coder_free(C *c) { free(c->b); free(c); }
static int bit(C *c, int v, uint32_t p1) {         /* p1 = chance of a 1, of 65536 */
    uint32_t mid = c->lo + (uint32_t)(((uint64_t)(c->hi - c->lo) * p1) >> 16);
    if (c->dec) v = c->x <= mid;
    if (v) c->hi = mid; else c->lo = mid + 1;
    while (!((c->lo ^ c->hi) >> 24)) {
        if (c->dec) c->x = c->x << 8 | next(c); else put(c, c->hi >> 24);
        c->lo <<= 8; c->hi = c->hi << 8 | 255; }
    return v; }
static int count_bit(C *c, int v, uint32_t *n) {   /* n[0], n[1] = zeros and ones seen so far */
    uint32_t p = (uint32_t)((2.0 * n[1] + 1) / (2.0 * (n[0] + n[1]) + 2) * 65536);
    v = bit(c, v, p < 2 ? 2 : p > 65534 ? 65534 : p); n[v]++; return v; }
long raw(C *c, long v, int bits) { long r = 0; while (bits--) r = r << 1 | bit(c, v >> bits & 1, 32768); return r; }
static long golomb(C *c, long v, int s) {          /* v >= 0 */
    long u = (v >> s) + 1; int k = 0;
    if (!c->dec) while (u >> (k + 1)) k++;
    int i = 0; while (bit(c, i < k, 32768)) i++;
    long r = 1L << i | raw(c, u & ((1L << i) - 1), i);
    return (r - 1) << s | raw(c, v & ((1L << s) - 1), s); }
void plain(C *c, int32_t *k, long n, int s) {
    for (long i = 0; i < n; i++) { long a = golomb(c, labs(k[i]), s); k[i] = a && raw(c, k[i] < 0, 1) ? -a : a; } }
static int place(double v, const double *t, int n) { int i = 0; while (i < n && v > t[i]) i++; return i; }
/* The writer may choose a smaller number than the nearest one: x = wanted value in steps, worth = error (in steps squared) one bit must save.
   The bits come from the counts at this moment, so they are the true cost of this number. */
static int cheapest(double x, double shift, double worth, uint32_t (*n)[2], int stride) {
    double a = fabs(x), bits = 0, best = 1e300; int top = (int)(a + .5 + shift), pick = 0; if (top > 14) return top;
    for (int v = 0; v <= top; v++) {
        double p = (2.0 * n[v * stride][1] + 1) / (2.0 * (n[v * stride][0] + n[v * stride][1]) + 2);
        double d = a - (v ? v - shift : 0), cost = d * d + worth * (bits + (v < 14 ? -log2(1 - p) : 0) + (v > 0));
        if (cost < best) { best = cost; pick = v; }
        bits -= log2(p); }
    return pick; }
/* One mark per square, 1 = nothing stored in it. Context: the marks to the left, above, in the larger level and of the brightness. */
void mark_all(C *c, int32_t *m, const int32_t *old, int old_w, const int32_t *bright, uint32_t (*cells)[2], int h, int w) {   /* m = 1: empty square */
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int32_t *q = m + (long)y * w + x;
        int context = (x ? q[-1] : 0) + 2 * (y ? q[-w] : 0) + 4 * (old ? old[(long)(y >> 1) * old_w + (x >> 1)] : 0) + (bright ? 8 + 8 * bright[(long)y * w + x] : 0);
        *q = count_bit(c, *q, cells[context]); } }
/* One step: all blocks (parts = 1) or one half of the checkerboard (parts = 2). near / far = hints from finished parts.
   x_wanted: the writer still chooses the numbers. marks: skip the squares of side x side blocks that are marked as empty. */
void numbers(C *c, int32_t *k, const double *x_wanted, double shift, double worth, const double *near, const double *far, int h, int w, int tall, int wide, int parts, int part,
             const int32_t *marks, int marks_w, int side) {
    static const double T1[] = {.5, 1.2, 2.2, 3.2, 4.7, 6.7, 9.7, 15}, T2[] = {.15, .4, .8, 1.4, 2.4, 4.5};
    static const int D[8][3] = {{-1,0,2},{0,-1,2},{0,1,2},{1,0,2},{-1,-1,1},{-1,1,1},{1,-1,1},{1,1,1}};
    uint32_t seen[15][63][2]; memset(seen, 0, sizeof seen);
    for (int y = 0; y < tall; y++) for (int x = 0; x < wide; x++) {   /* the rest is outside the picture */
        if ((parts == 2 && ((x + y) & 1) != part) || (marks && marks[(long)(y / side) * marks_w + x / side])) continue;
        int num = 0, den = 0; long i = (long)y * w + x;
        for (int d = 0; d < 8; d++) {
            int Y = y + D[d][0], X = x + D[d][1]; if (Y < 0 || X < 0 || Y >= h || X >= w) continue;
            int o = parts == 2 ? (X + Y) & 1 : 0;
            if (o < part || (o == part && (D[d][0] < 0 || (D[d][0] == 0 && D[d][1] < 0)))) { num += D[d][2] * abs(k[(long)Y * w + X]); den += D[d][2]; } }
        int ctx = place(6.0 * num / (den ? den : 1) + near[i], T1, 8) * 7 + place(far[i], T2, 6), a = 0;
        if (x_wanted && !c->dec) { int b = cheapest(x_wanted[i], shift, worth, &seen[0][ctx], 63); k[i] = x_wanted[i] < 0 ? -b : b; }
        int v = abs(k[i]);
        while (a < 14 && count_bit(c, v > a, seen[a][ctx])) a++;
        if (a == 14) a += golomb(c, v - 14, 0);
        k[i] = a && raw(c, k[i] < 0, 1) ? -a : a; } }
