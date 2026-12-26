// SPDX-License-Identifier: GPL-2.0-only
#include "chip.h"
#include <string.h>
const chip_mode chip_modes[] = {
    {1920, 1080, 0x81}, {1680, 1050, 0x78}, {1600, 1200, 0x73}, {1440, 900, 0x6b}, {1400, 1050, 0x67}, {1366, 768, 0x66}, {1360, 768, 0x64},
    {1280, 1024, 0x60}, {1280, 960, 0x5b}, {1280, 800, 0x57}, {1280, 768, 0x54}, {1280, 720, 0x4f}, {1024, 768, 0x47}, {800, 600, 0x42}, {640, 480, 0x40},
};
const int chip_mode_count = sizeof chip_modes / sizeof *chip_modes;
static const chip_mode quiet = {720, 480, 0x02};
const chip_mode *chip_find(int w, int h) {
    for (int i = 0; i < chip_mode_count; i++) if (chip_modes[i].w == w && chip_modes[i].h == h) return &chip_modes[i];
    return 0;
}
int chip_read(uint16_t reg) {
    uint8_t d[8] = {0xb5, reg >> 8, reg & 0xff};
    int e = usb_report(0, d);
    if (e) return e < 0 ? e : -e;
    memset(d, 0, 8);
    e = usb_report(1, d);
    return e ? (e < 0 ? e : -e) : d[3];
}
static int put(uint8_t cmd, int a, int b, int c, int d, int e, int f) {
    uint8_t r[8] = {0xa6, cmd, a, b, c, d, e, f};
    return usb_report(0, r);
}
int chip_port(void) { return chip_read(0x31); }
int chip_plugged(void) { int v = chip_read(0x32); return v < 0 ? v : v == 1; }
int chip_edid(uint8_t e[128]) {
    for (int i = 0; i < 128; i++) { int v = chip_read(0xc000 + i); if (v < 0) return v; e[i] = v; }
    return 0;
}
void chip_parse_edid(const uint8_t e[128], chip_screen *s) {
    static const uint8_t head[8] = {0, 255, 255, 255, 255, 255, 255, 0};
    uint8_t sum = 0;
    memset(s, 0, sizeof *s);
    for (int i = 0; i < 128; i++) sum += e[i];
    if (memcmp(e, head, 8) || sum) return;
    s->ok = 1; s->product = e[10] | e[11] << 8;
    if (e[54] | e[55]) {
        s->w = e[56] | (e[58] & 0xf0) << 4; s->h = e[59] | (e[61] & 0xf0) << 4;
        s->mm_w = e[66] | (e[68] & 0xf0) << 4; s->mm_h = e[67] | (e[68] & 15) << 8;
    }
    for (int o = 54; o < 126; o += 18)
        if (!e[o] && !e[o + 1] && e[o + 3] == 0xfc)
            for (int i = 0; i < 13 && e[o + 5 + i] >= 32 && e[o + 5 + i] < 127; i++) s->name[i] = e[o + 5 + i];
    for (int i = 14; i >= 0; i--) { if (s->name[i] == ' ') s->name[i] = 0; else if (s->name[i]) break; }
}
static int set(const chip_mode *m) {
    int e, v, wh = m->w >> 8, wl = m->w & 255, hh = m->h >> 8, hl = m->h & 255;
    if ((e = put(4, 0, 0, 0, 0, 0, 0))) return e;
    if ((v = chip_read(0x30)) < 0 || (v = chip_read(0x33)) < 0 || (v = chip_read(0xc620)) < 0) return v;
    if ((e = put(3, 3, 0, 0, 0, 0, 0))) return e;
    if ((e = put(1, wh, wl, hh, hl, 0x22, 0))) return e;
    if ((e = put(2, m->code, 1, wh, wl, hh, hl))) return e;
    if ((e = put(4, 1, 0, 0, 0, 0, 0))) return e;
    return put(5, 1, 0, 0, 0, 0, 0);
}
int chip_start(const chip_mode *m) {
    int e = set(&quiet);                           // as the Linux driver does, it avoids odd behaviour
    if (!e) e = put(7, 1, 2, 0, 0, 0, 0);
    return e ? e : set(m);
}
// The first time a program talks to it, the adapter hides its drive with the installers and plugs itself in again
int chip_reach(void) {
    int r = 1, told = 0;
    usb_drive_away();
    for (int i = 0; i < 16; i++) {
        r = usb_open();
        if (r == 1 && !told) return 1;
        if (!r) {
            int ok = chip_read(0x31) >= 0;
            if (ok) { usb_wait(500); ok = chip_read(0x31) >= 0; }      // it may go a moment later
            if (ok) return 0;
            usb_close(); r = -1;
            if (!told) say("the adapter hides its small drive and plugs itself in again, waiting");
        }
        told = 1;
        usb_wait(500);
    }
    return r;
}
int chip_stop(void) { return put(7, 0, 0, 0, 0, 0, 0); }
