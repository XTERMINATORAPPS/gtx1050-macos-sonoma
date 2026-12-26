// nvweb_paint.h - puts a finished frame into the picture memory of an output. SPDX-License-Identifier: GPL-3.0-only
// Plain C++ without kernel headers, so the same code runs in the offline test.
//
// The picture memory is on the card, behind the PCI bus: writing a whole 1080p frame there takes 8 ms and more. A copy of
// what is on the screen is kept in normal memory, and only the 64-byte pieces that differ are written.
#pragma once
#include <stdint.h>
struct PaintShadow { uint64_t *buf; uint64_t bytes; uint32_t w, h; int32_t epoch; const void *dst; bool valid; uint32_t sweep; };
enum { kPaintSweep = 60 };      // every frame also rewrites 1/60 of the rows, so a stray pixel cannot stay
static inline void paintStore(volatile uint64_t *d, uint64_t v) { __asm__ __volatile__("movnti %1, %0" : "=m"(*d) : "r"(v)); }

// 32-bit pixels, w at most the row length on both sides, all rows 8-byte aligned. Returns the number of pieces written.
static uint32_t paintFrame(volatile uint8_t *dst, uint32_t dpitch, const volatile uint8_t *src, uint32_t spitch, uint32_t w, uint32_t h, PaintShadow *s)
{
    const uint32_t bytes = w * 4, lines = bytes / 64, row = (bytes + 63) / 64 * 8;     // the shadow's row length in 64-bit words
    const bool keep = s && s->buf && s->bytes >= (uint64_t)row * 8 * h, known = keep && s->valid && s->w == w && s->h == h;
    const uint32_t band = (h + kPaintSweep - 1) / kPaintSweep, from = known ? s->sweep * band : 0;
    uint32_t written = 0;
    if (keep) s->valid = false;
    for (uint32_t y = 0; y < h; y++) {
        const volatile uint64_t *a = (const volatile uint64_t *)(src + (uint64_t)y * spitch);
        volatile uint64_t *d = (volatile uint64_t *)(dst + (uint64_t)y * dpitch);
        uint64_t *k = keep ? s->buf + (uint64_t)y * row : nullptr;
        const bool all = !known || (y >= from && y < from + band);
        for (uint32_t i = 0; i < lines; i++, a += 8, d += 8) {
            const uint64_t v0 = a[0], v1 = a[1], v2 = a[2], v3 = a[3], v4 = a[4], v5 = a[5], v6 = a[6], v7 = a[7];
            if (!all && !((v0 ^ k[0]) | (v1 ^ k[1]) | (v2 ^ k[2]) | (v3 ^ k[3]) | (v4 ^ k[4]) | (v5 ^ k[5]) | (v6 ^ k[6]) | (v7 ^ k[7]))) { k += 8; continue; }
            paintStore(d, v0); paintStore(d + 1, v1); paintStore(d + 2, v2); paintStore(d + 3, v3);
            paintStore(d + 4, v4); paintStore(d + 5, v5); paintStore(d + 6, v6); paintStore(d + 7, v7);
            if (k) { k[0] = v0; k[1] = v1; k[2] = v2; k[3] = v3; k[4] = v4; k[5] = v5; k[6] = v6; k[7] = v7; k += 8; }
            written++;
        }
        const volatile uint32_t *a4 = (const volatile uint32_t *)a; volatile uint32_t *d4 = (volatile uint32_t *)d; uint32_t *k4 = (uint32_t *)k;
        for (uint32_t i = 0; i < (bytes % 64) / 4; i++) {
            const uint32_t v = a4[i];
            if (all || !k4 || k4[i] != v) { d4[i] = v; if (k4) k4[i] = v; }
        }
    }
    __asm__ __volatile__("sfence" ::: "memory");
    if (keep) { s->w = w; s->h = h; s->sweep = known ? (s->sweep + 1) % kPaintSweep : 0; s->valid = true; }
    return written;
}
