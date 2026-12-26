// SPDX-License-Identifier: GPL-2.0-only
// What changed on the screen -> what is sent to the adapter
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct { int x1, y1, x2, y2; } rect;      // x2,y2 not included; empty when x1 >= x2
typedef struct { int w, h, sw, sh, turn; uint8_t *shadow; rect dirty, last; int fresh; } frame;   // w,h: signal; sw,sh: desktop
int    frame_init(frame *f, int sw, int sh, int turn);   // size of the desktop, 0/90/180/270. 0 = ok
void   frame_free(frame *f);
void   frame_all(frame *f);                        // everything has to be sent again
int    frame_feed(frame *f, const uint8_t *bgra, size_t stride);   // 1 = something changed
size_t frame_max(const frame *f);
size_t frame_take(frame *f, uint8_t *out);         // 0 = nothing to send
void   frame_failed(frame *f);                     // the last one did not arrive
