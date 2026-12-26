// SPDX-License-Identifier: GPL-2.0-only
#include "frame.h"
#include <stdlib.h>
#include <string.h>
static rect join(rect a, rect b) {
    if (a.x1 >= a.x2) return b;
    if (b.x1 >= b.x2) return a;
    if (b.x1 < a.x1) a.x1 = b.x1;
    if (b.y1 < a.y1) a.y1 = b.y1;
    if (b.x2 > a.x2) a.x2 = b.x2;
    if (b.y2 > a.y2) a.y2 = b.y2;
    return a;
}
int frame_init(frame *f, int sw, int sh, int turn) {
    memset(f, 0, sizeof *f);
    int side = turn == 90 || turn == 270, w = side ? sh : sw, h = side ? sw : sh;
    if (w < 2 || h < 1 || w > 1920 || h > 1200 || (w & 1)) return -1;
    f->w = w; f->h = h; f->sw = sw; f->sh = sh; f->turn = turn;
    f->shadow = calloc((size_t)w * h, 4);
    if (!f->shadow) return -1;
    frame_all(f);
    return 0;
}
// where a part of the desktop lies in the signal
static rect turned(const frame *f, rect r) {
    switch (f->turn) {
    case 90:  return (rect){r.y1, f->sw - r.x2, r.y2, f->sw - r.x1};
    case 180: return (rect){f->sw - r.x2, f->sh - r.y2, f->sw - r.x1, f->sh - r.y1};
    case 270: return (rect){f->sh - r.y2, r.x1, f->sh - r.y1, r.x2};
    default:  return r;
    }
}
void frame_free(frame *f) { free(f->shadow); memset(f, 0, sizeof *f); }
void frame_all(frame *f) { f->dirty = f->last = (rect){0, 0, f->sw, f->sh}; f->fresh = 1; }
void frame_failed(frame *f) { frame_all(f); }
int frame_feed(frame *f, const uint8_t *src, size_t stride) {
    rect r = {f->sw, f->sh, 0, 0};
    size_t n = (size_t)f->sw * 4;
    for (int y = 0; y < f->sh; y++) {
        const uint8_t *s = src + (size_t)y * stride;
        uint8_t *d = f->shadow + (size_t)y * n;
        if (!memcmp(s, d, n)) continue;
        size_t a = 0, b = n;
        while (b - a > 32 && !memcmp(s + a, d + a, 32)) a += 32;
        while (b - a > 32 && !memcmp(s + b - 32, d + b - 32, 32)) b -= 32;
        memcpy(d + a, s + a, b - a);
        if ((int)(a / 4) < r.x1) r.x1 = (int)(a / 4);
        if ((int)(b / 4) > r.x2) r.x2 = (int)(b / 4);
        if (y < r.y1) r.y1 = y;
        r.y2 = y + 1;
    }
    if (r.x1 >= r.x2) return 0;
    f->dirty = join(f->dirty, r);
    return 1;
}
size_t frame_max(const frame *f) { return (size_t)f->w * f->h * 2 + 16; }
static void convert(uint8_t *restrict p, const uint8_t *restrict s, int w) {
    for (int i = 0; i < w / 2; i++) {
        int b1 = s[8*i], g1 = s[8*i+1], r1 = s[8*i+2], b2 = s[8*i+4], g2 = s[8*i+5], r2 = s[8*i+6];
        int bs = b1 + b2, gs = g1 + g2, rs = r1 + r2;
        p[4*i]     = (uint8_t)(((257 << 16) - 9676 * rs - 18996 * gs + 28672 * bs) >> 17);
        p[4*i + 1] = (uint8_t)(((33 << 15) + 16763 * r1 + 32904 * g1 + 6391 * b1) >> 16);
        p[4*i + 2] = (uint8_t)(((257 << 16) + 28672 * rs - 24009 * gs - 4663 * bs) >> 17);
        p[4*i + 3] = (uint8_t)(((33 << 15) + 16763 * r2 + 32904 * g2 + 6391 * b2) >> 16);
    }
}
size_t frame_take(frame *f, uint8_t *out) {
    rect cur = f->dirty;
    if (cur.x1 >= cur.x2) return 0;
    // the adapter has two pictures and swaps them, so what the previous one had goes along
    rect r = turned(f, join(cur, f->last));
    r.x1 &= ~1; r.x2 = (r.x2 + 1) & ~1;
    int w = r.x2 - r.x1, h = r.y2 - r.y1;
    uint8_t *p = out;
    *p++ = 0xff; *p++ = 0;
    *p++ = r.x1 >> 4; *p++ = (r.x1 << 4 | r.y1 >> 8) & 0xff; *p++ = r.y1 & 0xff;
    *p++ = w >> 4;    *p++ = (w << 4 | h >> 8) & 0xff;       *p++ = h & 0xff;
    // turned pictures are collected 16 lines at a time, so the memory is read along its rows
    enum { N = 16 };
    static _Thread_local uint32_t line[N][1920];
    const uint32_t *px = (const uint32_t *)(const void *)f->shadow;
    for (int y0 = r.y1; y0 < r.y2; y0 += N) {
        int rows = r.y2 - y0 < N ? r.y2 - y0 : N;
        if (f->turn) for (int x = 0; x < w; x++) {
            int dx = r.x1 + x;
            if (f->turn == 90)       { const uint32_t *q = px + (size_t)dx * f->sw + (f->sw - 1 - y0);  for (int k = 0; k < rows; k++) line[k][x] = q[-k]; }
            else if (f->turn == 270) { const uint32_t *q = px + (size_t)(f->sh - 1 - dx) * f->sw + y0;  for (int k = 0; k < rows; k++) line[k][x] = q[k]; }
            else break;
        }
        if (f->turn == 180) for (int k = 0; k < rows; k++) { const uint32_t *q = px + (size_t)(f->sh - 1 - y0 - k) * f->sw + (f->sw - 1 - r.x1); for (int x = 0; x < w; x++) line[k][x] = q[-x]; }
        for (int k = 0; k < rows; k++, p += w * 2)
            convert(p, f->turn ? (const uint8_t *)line[k] : f->shadow + ((size_t)(y0 + k) * f->sw + r.x1) * 4, w);
    }
    memset(p, 0, 8); p[0] = 0xff; p[1] = 0xc0; p += 8;
    f->last = cur; f->dirty = (rect){0, 0, 0, 0}; f->fresh = 0;
    return (size_t)(p - out);
}
