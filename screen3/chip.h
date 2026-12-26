// SPDX-License-Identifier: GPL-2.0-only
// MacroSilicon MS912x (USB 534d:6021). Register numbers and order as in the open Linux driver ms912x by Ho Jie Feng
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct { int w, h, code; } chip_mode;
typedef struct { int ok, w, h, mm_w, mm_h, product; char name[16]; } chip_screen;
extern const chip_mode chip_modes[];
extern const int chip_mode_count;
const chip_mode *chip_find(int w, int h);
void chip_parse_edid(const uint8_t e[128], chip_screen *s);
int  chip_read(uint16_t reg);                      // value, or < 0
int  chip_port(void);
int  chip_plugged(void);                           // 1 yes, 0 no, < 0 error
int  chip_edid(uint8_t e[128]);
int  chip_start(const chip_mode *m);               // screen on in this resolution, 0 = ok
int  chip_stop(void);
int  chip_reach(void);                             // opens the adapter and waits while it hides its drive. 0 ok, 1 not plugged in
// the USB part (usb.c on the Mac, a simulated chip in the tests). 0 = ok
int  usb_open(void);                               // 0 ok, 1 not plugged in, else error
void usb_close(void);
void usb_drive_away(void);                         // unmounts the adapter's own small drive, nothing else
void usb_wait(int ms);
int  usb_report(int in, uint8_t d[8]);
int  usb_send(uint8_t *d, size_t n);
int  usb_speed(void);                              // 1, 2 or 3
extern void (*say)(const char *fmt, ...);
