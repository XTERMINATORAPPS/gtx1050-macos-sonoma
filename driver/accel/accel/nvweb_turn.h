// nvweb_turn.h - rotation for NVIDIA's screens. SPDX-License-Identifier: GPL-3.0-only
//
// macOS offers Rotation only for a driver that says it can turn a picture, and then describes a turned mode as "1080x1920
// on a 1920x1080 signal, axes swapped". WindowServer draws the frame turned already, so the signal and the picture memory
// stay as they are. NVIDIA's 2018 driver says it cannot, and must never see such a mode. This translates in between: it is
// told of a plain 1920x1080 mode, macOS gets the turned one back. Everything passes through one method, doDriverIO.
enum { kTurnSlots = 96, kCsSetDetailed = 31, kCsSetScaler = 36, kCsGetNextRes = 17, kCsGetVideo = 18, kCsGetScalerInfo = 35, kCsGetScaler = 36, kCsSwitchMode = 10, kCsDrawCursor = 23,
       kCmdControl = 128 + 4, kCmdStatus = 128 + 5, kStateReady = 0, kTurnFlags = 0xf0, kTurnSwap = 0x10, kTurnX = 0x20, kTurnY = 0x40, kCanTurn = 0x20 };
struct TurnScaler { uint32_t size, version, r1, r2; uint32_t mode, seed, state, r3; uint32_t flags, w, h, insetX, insetY, r6, r7, r8; };
struct TurnInfo { uint32_t size, version, r1, r2; uint32_t features, maxW, maxH, r3, r4, r5, r6, r7; };
struct TurnTiming { uint32_t size, type, version, r0; uint32_t mode, seed, state, alias; uint32_t config, levels; uint64_t clock, minClock, maxClock;
                    uint32_t w, hBlank, hOff, hPulse, h, vBlank, vOff, vPulse; uint32_t rest[16]; };
struct TurnRect { int16_t top, left, bottom, right; };
struct TurnVP { uint32_t base, rowBytes; TurnRect bounds; int16_t version, packType; uint32_t packSize, hRes, vRes; int16_t type, size, count, cmp; uint32_t plane; };
struct TurnVideo { uint32_t mode; uint16_t depth; TurnVP *vp; };
struct TurnSwitch { uint16_t depth; uint32_t mode; };
struct TurnDraw { int32_t x, y; uint32_t visible; };
struct TurnPB { uint8_t a[0x1a]; uint16_t code; void *params; };
static_assert(sizeof(TurnScaler) == 64 && sizeof(TurnInfo) == 48 && offsetof(TurnTiming, w) == 0x40 && offsetof(TurnTiming, h) == 0x50, "NVIDIA's records");
static_assert(sizeof(TurnTiming) == 0xa0 && offsetof(TurnPB, code) == 0x1a && offsetof(TurnPB, params) == 0x20 && offsetof(TurnVideo, vp) == 8, "Apple's records");
static_assert(offsetof(TurnSwitch, mode) == 4, "Apple's switch record");
static_assert(offsetof(TurnVP, bounds) == 8 && offsetof(TurnVP, size) == 34, "Apple's picture record");

struct TurnSlot { uint32_t mode, alias, flags, w, h, used; TurnTiming t; };   // one of NVIDIA's programmable modes
struct TurnHead { TurnSlot s[kTurnSlots]; uint32_t clock; bool raw;
                  uint32_t now, w, h;                          // the mode on the screen: how it is turned, and its signal
                  uint32_t imageW, imageH, imageFlags; void *image; bool haveImage; };   // the pointer as NVIDIA has it
// The pointer is drawn by the card over the finished picture, so its image and its place have to be turned here.
// w x h pixels in, turned in place; tmp holds as many. The size may come out swapped.
template <class P> static void turnImage(P *img, P *tmp, uint32_t w, uint32_t h, uint32_t flags)
{
    const bool swap = flags & kTurnSwap, ix = flags & kTurnX, iy = flags & kTurnY;
    const uint32_t dw = swap ? h : w, dh = swap ? w : h;
    for (uint32_t i = 0; i < w * h; i++) tmp[i] = img[i];
    for (uint32_t y = 0; y < dh; y++) for (uint32_t x = 0; x < dw; x++) {
        const uint32_t ux = iy ? dw - 1 - x : x, uy = ix ? dh - 1 - y : y;
        img[y * dw + x] = tmp[(swap ? ux : uy) * w + (swap ? uy : ux)];
    }
}
// x, y: upper left corner of the image on the turned desktop -> on the signal. imageW/H are the image's size on the desktop.
static void turnPlace(const TurnHead *t, int32_t *x, int32_t *y)
{
    const bool swap = t->now & kTurnSwap;
    int32_t px = swap ? *y : *x, py = swap ? *x : *y;
    if (t->now & kTurnY) px = (int32_t)t->w - px - (int32_t)(swap ? t->imageH : t->imageW);
    if (t->now & kTurnX) py = (int32_t)t->h - py - (int32_t)(swap ? t->imageW : t->imageH);
    *x = px; *y = py;
}
int gTurnState, gTurnModes, gTurnRefused, gTurnPlain;

template <class Call> static int turnIO(TurnHead *t, uint32_t cmd, TurnPB *pb, Call next)
{
    if (!t || !pb || !pb->params || (cmd != kCmdControl && cmd != kCmdStatus)) return next();
    auto find = [&](uint32_t mode, bool alias) -> TurnSlot * {
        if (mode) for (TurnSlot &s : t->s) if (s.mode && (s.mode == mode || (alias && s.alias == mode))) return &s;
        return nullptr;
    };
    if (cmd == kCmdControl && pb->code == kCsSetDetailed) {
        TurnTiming *d = (TurnTiming *)pb->params;
        const TurnTiming asked = *d;
        const int r = next();
        if (r || d->size != sizeof *d || !asked.mode) return r;
        if (asked.alias) for (TurnSlot &s : t->s) if (s.alias == asked.alias && s.mode != asked.mode) s.mode = s.alias = s.flags = 0;
        TurnSlot *s = find(asked.mode, false);
        if (!asked.alias) { if (s) s->mode = s->flags = 0; return r; }          // set free
        if (!s) { s = &t->s[0]; for (TurnSlot &x : t->s) { if (!x.mode) { s = &x; break; } if (x.used < s->used) s = &x; } }
        s->mode = asked.mode; s->alias = asked.alias; s->flags = 0; s->w = s->h = 0; s->used = ++t->clock; s->t = asked;
        return r;
    }
    if (cmd == kCmdControl && pb->code == kCsDrawCursor) {
        TurnDraw *d = (TurnDraw *)pb->params;
        if (!t->now || !t->haveImage) return next();
        const int32_t x = d->x, y = d->y;
        turnPlace(t, &d->x, &d->y);
        const int r = next();
        d->x = x; d->y = y;
        return r;
    }
    if (cmd == kCmdControl && pb->code == kCsSwitchMode) {
        const uint32_t mode = ((TurnSwitch *)pb->params)->mode;
        const int r = next();
        if (r) return r;
        TurnSlot *s = find(mode, true);
        t->w = s ? s->t.w : 0; t->h = s ? s->t.h : 0; t->now = s ? s->flags : 0;
        return r;
    }
    if (cmd == kCmdControl && pb->code == kCsSetScaler) {
        TurnScaler *c = (TurnScaler *)pb->params;
        TurnSlot *s = c->size == sizeof *c ? find(c->mode, false) : nullptr;
        if (s) s->flags = 0;
        if (c->size != sizeof *c || !(c->flags & kTurnFlags)) return next();
        const uint32_t flags = c->flags, w = c->w, h = c->h;
        const bool swap = flags & kTurnSwap;
        if (!s || c->insetX || c->insetY || (swap ? h : w) != s->t.w || (swap ? w : h) != s->t.h) { gTurnRefused++; return (int)0xe00002c7; }
        c->flags &= ~(uint32_t)kTurnFlags; c->w = s->t.w; c->h = s->t.h;
        int r = next();
        if (r) {                                                              // no 1:1 scaling: the same mode without a scaler
            TurnTiming *d = &s->t; const uint32_t seed = d->seed, state = d->state;
            d->seed = c->seed; d->state = kStateReady;
            void *p = pb->params; pb->params = d; pb->code = kCsSetDetailed;
            r = next();
            pb->params = p; pb->code = kCsSetScaler; c->seed = d->seed; d->seed = seed; d->state = state;
            if (!r) gTurnPlain++;
        }
        c->flags = flags; c->w = w; c->h = h;
        if (!r) { s->flags = flags & kTurnFlags; s->w = w; s->h = h; gTurnModes++; }
        return r;
    }
    if (cmd != kCmdStatus) return next();
    const int r = next();
    if (r) {
        // a turned mode without a scaler of its own still has to describe itself as turned
        if (pb->code != kCsGetScaler) return r;
        TurnScaler *c = (TurnScaler *)pb->params;
        TurnSlot *s = c->size == sizeof *c ? find(c->mode, true) : nullptr;
        if (!s || !s->flags) return r;
        c->flags = s->flags; c->w = s->w; c->h = s->h; c->insetX = c->insetY = 0;
        return 0;
    }
    if (pb->code == kCsGetScalerInfo) {
        TurnInfo *i = (TurnInfo *)pb->params;
        if (i->size == sizeof *i) i->features |= kCanTurn;
    } else if (pb->code == kCsGetScaler) {
        TurnScaler *c = (TurnScaler *)pb->params;
        TurnSlot *s = c->size == sizeof *c ? find(c->mode, true) : nullptr;
        if (s && s->flags) { c->flags = (c->flags & ~(uint32_t)kTurnFlags) | s->flags; c->w = s->w; c->h = s->h; c->insetX = c->insetY = 0; }
    } else if (pb->code == kCsGetVideo && !t->raw) {
        TurnVideo *v = (TurnVideo *)pb->params;
        TurnSlot *s = find(v->mode, true);
        if (v->vp && s && (s->flags & kTurnSwap)) {
            // row length without padding: whatever macOS computes from these numbers stays inside the picture memory
            TurnVP *p = v->vp;
            const int16_t w = p->bounds.right; p->bounds.right = p->bounds.bottom; p->bounds.bottom = w;
            p->rowBytes = (uint32_t)p->bounds.right * (uint32_t)(p->size / 8);
        }
    }
    return r;
}
