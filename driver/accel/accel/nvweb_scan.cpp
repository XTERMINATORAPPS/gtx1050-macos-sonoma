// nvweb_scan.cpp - where the picture of each of NVIDIA's own screens (class NVDA, web driver) sits, for NVAccel.
// SPDX-License-Identifier: GPL-3.0-only
//
// NVIDIA's display driver keeps driving the outputs: modes, EDID, cursor, hot-plug. It only says, through IOFramebuffer's
// public calls, where the visible picture is and how it is laid out; NVAccel writes finished frames there.
// The question is asked on the framebuffer's own work loop, never from the thread that shows a frame: that thread holds
// the display pipe's gate, and the framebuffer calls into the pipe with its own gate held.
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include "nvweb_scan.h"
#include "nvweb_turn.h"

static IOSimpleLock *gLock;
static NVWebScan gScan[NVWEB_HEADS];
// A picture's mapping is kept for good: a frame may still be on its way into it when the mode changes. A card has a
// handful of picture addresses, so the list stays short.
static struct { uint64_t phys, len; IOMemoryMap *map; } gMaps[32];

// Counts whatever may have changed what an output's picture memory holds; the next frame is then written whole.
static volatile SInt32 gEpoch[NVWEB_HEADS], gModes[NVWEB_HEADS];
int nvwebModeCount(unsigned head) { return head < NVWEB_HEADS ? (int)__atomic_load_n(&gModes[head], __ATOMIC_ACQUIRE) : 0; }
static void newEpoch(unsigned head) { if (head < NVWEB_HEADS) OSAddAtomic(1, &gEpoch[head]); }
int nvwebEpoch(unsigned head) { return head < NVWEB_HEADS ? (int)__atomic_load_n(&gEpoch[head], __ATOMIC_ACQUIRE) : 0; }
// NVIDIA's display code makes its working memory (0x328 in this one version, see the checks in nvwebTurn) when macOS opens
// the output, and does not check for it: before that, nothing may ask it about modes.
bool nvwebOpened(IOService *fb) { return fb && *(void *const volatile *)((const uint8_t *)fb + 0x328) != nullptr; }

bool nvwebIsNvda(IOService *fb) { return fb && fb->metaCast("NVDA") && OSDynamicCast(IOFramebuffer, fb); }

static void *mapPicture(uint64_t phys, uint64_t len)
{
    unsigned i = 0;
    for (; i < sizeof gMaps / sizeof gMaps[0] && gMaps[i].map; i++)
        if (gMaps[i].phys == phys && gMaps[i].len == len) return (void *)gMaps[i].map->getVirtualAddress();
    if (i == sizeof gMaps / sizeof gMaps[0]) { IOLog("NVAccel: screens: no room for another picture address\n"); return nullptr; }
    IODeviceMemory *d = IODeviceMemory::withRange((IOPhysicalAddress)phys, (IOPhysicalLength)len);
    IOMemoryMap *m = d ? d->map(kIOMapWriteCombineCache) : nullptr;
    if (d) d->release();
    if (!m) return nullptr;
    gMaps[i].phys = phys; gMaps[i].len = len; gMaps[i].map = m;
    return (void *)m->getVirtualAddress();
}

static TurnHead *gTurn[NVWEB_HEADS];
static IOFramebuffer *gTurnFb[NVWEB_HEADS];
static TurnHead *turnOf(void *fb) { for (unsigned i = 0; i < NVWEB_HEADS; i++) if (gTurnFb[i] == fb) return gTurn[i]; return nullptr; }

// NVIDIA's display code keeps a record of the picture it shows: its size, and its RM client, device and memory handles. The
// places are the ones its own mode-setting code reads (NVDAResmanWeb 387.10.10.10.40.140, 0x2bb52b-0x2bb5ad and 0x2b4fbd);
// they are only looked at in that one version (nvwebTurn checks it), and what is there has to agree with the card's record.
// NVAccel compares pixels before it relies on it.
static bool kernelAddress(const void *p) { return (uintptr_t)p >= 0xffffff7f00000000ull && !((uintptr_t)p & 7); }
static void pictureHandles(IOFramebuffer *fb, NVWebScan *r, uint64_t need)
{
    if (gTurnState != 1) return;
    const uint8_t *ctx = *(const uint8_t *const *)((const uint8_t *)fb + 0x328);
    if (!kernelAddress(ctx)) return;
    const uint8_t *card = *(const uint8_t *const *)(ctx + 0x6398), *pic = *(const uint8_t *const *)(ctx + 0x5a90), *other = *(const uint8_t *const *)(ctx + 0x5a98);
    if (!kernelAddress(card) || !kernelAddress(pic) || (other && other != pic)) return;    // two pictures: which one is shown is not certain
    const uint32_t c = *(const uint32_t *)(pic + 0x2c), d = *(const uint32_t *)(pic + 0x30), m = *(const uint32_t *)(pic + 0x34);
    const uint64_t size = *(const uint64_t *)(pic + 0x10) & ~4095ull;
    if (!c || !d || !m || c != *(const uint32_t *)(card + 0x1878) || d != *(const uint32_t *)(card + 0x187c) || size < need || size > (256ull << 20)) return;
    r->hClient = c; r->hDevice = d; r->hMemory = m; r->memSize = size;
}

struct Ask { IOFramebuffer *fb; NVWebScan out; };
static IOReturn ask(OSObject *, void *a0, void *, void *, void *)
{
    Ask *q = (Ask *)a0;
    NVWebScan &r = q->out;
    if (!nvwebOpened(q->fb)) return kIOReturnNotReady;
    IODisplayModeID mode = 0; IOIndex depth = 0; IOPixelInformation pi;
    bzero(&pi, sizeof pi);
    if (q->fb->getCurrentDisplayMode(&mode, &depth) != kIOReturnSuccess) return kIOReturnNotReady;
    TurnHead *turn = turnOf(q->fb);
    if (turn) turn->raw = true;          // the picture as it lies in memory, not as it is turned for macOS
    const IOReturn got = q->fb->getPixelInformation(mode, depth, kIOFBSystemAperture, &pi);
    if (turn) turn->raw = false;
    if (got != kIOReturnSuccess) return kIOReturnNotReady;
    IODeviceMemory *m = q->fb->getApertureRange(kIOFBSystemAperture);
    if (!m) return kIOReturnNotReady;
    const uint64_t phys = m->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone), len = m->getLength();
    m->release();
    r.width = pi.activeWidth; r.height = pi.activeHeight; r.pitch = pi.bytesPerRow; r.bits = pi.bitsPerPixel;
    r.component = pi.bitsPerComponent; r.phys = phys; r.length = len;
    // The 1x1 mode of an output with no screen, and any layout but 32-bit with 8 bits a colour, take no frames.
    if (r.width < 320 || r.height < 200 || r.width > 16384 || r.height > 16384) return kIOReturnNoDevice;
    if (r.bits != 32 || r.component != 8) return kIOReturnUnsupported;
    if (!phys || (phys & 3) || (r.pitch & 3) || r.pitch < r.width * 4) return kIOReturnBadArgument;
    const uint64_t need = (uint64_t)r.pitch * (r.height - 1) + (uint64_t)r.width * 4;
    if (need > len) return kIOReturnOverrun;
    r.kva = mapPicture(phys, len);
    pictureHandles(q->fb, &r, need);
    return r.kva ? kIOReturnSuccess : kIOReturnVMError;
}

void nvwebRefresh(IOService *svc, unsigned head)
{
    if (head >= NVWEB_HEADS || !nvwebIsNvda(svc)) return;
    if (!gLock) {
        IOSimpleLock *l = IOSimpleLockAlloc();
        if (l && !OSCompareAndSwapPtr(nullptr, l, (void *volatile *)&gLock)) IOSimpleLockFree(l);
        if (!gLock) return;
    }
    Ask q; bzero(&q, sizeof q); q.fb = (IOFramebuffer *)svc;
    IOWorkLoop *wl = svc->getWorkLoop();
    const IOReturn r = wl ? wl->runAction(ask, svc, &q) : kIOReturnNotReady;
    if (r != kIOReturnSuccess) q.out.kva = nullptr;
    q.out.status = r;
    IOSimpleLockLock(gLock);
    const bool changed = memcmp(&gScan[head], &q.out, sizeof q.out) != 0;
    gScan[head] = q.out;
    IOSimpleLockUnlock(gLock);
    if (changed) { OSAddAtomic(1, &gModes[head]); newEpoch(head); }
    if (changed) IOLog("NVAccel: screens: output %u: %ux%u row %u, %u bits (%u per colour), picture 0x%llx + %llu -> 0x%x, memory 0x%x/0x%x %llu\n", head,
                       q.out.width, q.out.height, q.out.pitch, q.out.bits, q.out.component, q.out.phys, q.out.length, r, q.out.hClient, q.out.hMemory, q.out.memSize);
}

bool nvwebOnItsThread(IOService *svc) { IOWorkLoop *wl = svc ? svc->getWorkLoop() : nullptr; return wl && wl->inGate(); }

bool nvwebScan(unsigned head, NVWebScan *out)
{
    if (head >= NVWEB_HEADS || !gLock) { bzero(out, sizeof *out); return false; }
    IOSimpleLockLock(gLock);
    *out = gScan[head];
    IOSimpleLockUnlock(gLock);
    return out->kva != nullptr;
}

// ---- planes --------------------------------------------------------------------------------------------------------
// WindowServer (IOPresentment) asks the graphics driver what each output can do: command 0x921 for its timing, then
// 0x711 for its planes. NVIDIA's web driver answers the first; it is from 2018 and knows nothing of the second, and
// without it WindowServer has nowhere to put a picture ("Unable to acquire capabilities ... 0x2006", "No plane indices").
// The answer added here is NullMoth's (nvrm-agdc-k5.h): one plane, the size of the mode, no scaling. NVDC gets a copy of
// its own method table with that one method replaced; everything else still goes to NVIDIA's code.
#include <IOKit/IOUserClient.h>
#include "nvrm-agdc-k5.h"
int gPlanesState, gPlanesAsked, gPlanesGiven, gPlanesHeads, gPlanesOdd;

typedef IOReturn (*AgdcFn)(IOService *, unsigned int, unsigned long *, unsigned long, unsigned long *, unsigned long *, IOExternalMethodArguments *);
enum { kSlotStart = 184, kSlotStop = 185, kSlotClient = 239, kSlotVendor = 266, kSlots = 276, kFbCap = sizeof(NVAGDCFBExtCap) };
static AgdcFn gAgdcNext;

static bool planesFor(IOService *me, NVAGDCFBExtCap *c)
{
    const uint32_t idx = c->fbIndex;
    NVAGDCLinkConfig link; bzero(&link, sizeof link); link.id = (int32_t)idx;
    unsigned long n = sizeof link;
    if (gAgdcNext(me, NVK5_CMD_LINKCONFIG, (unsigned long *)&link, sizeof link, (unsigned long *)&link, &n, nullptr) != kIOReturnSuccess) return false;
    if (link.timing.hActive < 320 || link.timing.vActive < 200 || link.timing.hActive > 16384 || link.timing.vActive > 16384) return false;
    uint32_t t[NVK5_TIMING_WORDS] = {};
    t[NVK5_T_HVIS] = link.timing.hActive; t[NVK5_T_VVIS] = link.timing.vActive;
    nvk5_fill_planescaler(c, t);
    OSAddAtomic(1, (volatile SInt32 *)&gPlanesGiven);
    const UInt32 bit = 1u << idx;
    if (!(OSBitOrAtomic(bit, (volatile UInt32 *)&gPlanesHeads) & bit))
        IOLog("NVAccel: planes: output %u has one plane of %ux%u\n", idx, link.timing.hActive, link.timing.vActive);
    return true;
}

static IOReturn agdcHook(IOService *me, unsigned int cmd, unsigned long *in, unsigned long inSize, unsigned long *out, unsigned long *outSize,
                         IOExternalMethodArguments *args)
{
    if (cmd != NVK5_CMD_FBCAPEX) return gAgdcNext(me, cmd, in, inSize, out, outSize, args);
    OSAddAtomic(1, (volatile SInt32 *)&gPlanesAsked);
    const bool plain = in && out && outSize && inSize == kFbCap && *outSize >= kFbCap;
    if (plain) {
        const NVAGDCFBExtCap *q = (const NVAGDCFBExtCap *)in;
        if (q->type == NVK5_CAP_PLANESCALER && q->fbIndex < NVWEB_HEADS) {
            NVAGDCFBExtCap *c = (NVAGDCFBExtCap *)IOMalloc(kFbCap);
            if (c) {
                bcopy(in, c, kFbCap);
                const bool ok = planesFor(me, c);
                if (ok) { bcopy(c, out, kFbCap); *outSize = kFbCap; }
                IOFree(c, kFbCap);
                if (ok) return kIOReturnSuccess;
            }
        }
    } else if (args && (args->version == 1 || args->version == 2) && args->structureInputDescriptor && args->structureOutputDescriptor
               && args->structureInputDescriptor->getLength() == kFbCap && args->structureOutputDescriptor->getLength() >= kFbCap) {
        // the same question with its 6508 bytes still in the program's memory
        OSAddAtomic(1, (volatile SInt32 *)&gPlanesOdd);
        IOMemoryDescriptor *i = args->structureInputDescriptor, *o = args->structureOutputDescriptor;
        NVAGDCFBExtCap *c = (NVAGDCFBExtCap *)IOMalloc(kFbCap);
        bool ok = false;
        if (c) {
            if (i->prepare() == kIOReturnSuccess) { ok = i->readBytes(0, c, kFbCap) == kFbCap; i->complete(); }
            ok = ok && c->type == NVK5_CAP_PLANESCALER && c->fbIndex < NVWEB_HEADS && planesFor(me, c);
            if (ok && o->prepare() == kIOReturnSuccess) { ok = o->writeBytes(0, c, kFbCap) == kFbCap; o->complete(); } else ok = false;
            IOFree(c, kFbCap);
        }
        if (ok) { args->structureOutputDescriptorSize = kFbCap; return kIOReturnSuccess; }
    } else if (OSAddAtomic(1, (volatile SInt32 *)&gPlanesOdd) < 4)
        IOLog("NVAccel: planes: asked in an unexpected form: in %d %lu, out %d %lu, args %d\n", in != nullptr, inSize, out != nullptr,
              outSize ? *outSize : 0ul, args != nullptr);
    return gAgdcNext(me, cmd, in, inSize, out, outSize, args);
}

static bool under(IOService *s, IOService *pci)
{
    IORegistryEntry *up = s->getParentEntry(gIOServicePlane);
    for (int n = 0; up && up != pci && n < 6; n++) up = up->getParentEntry(gIOServicePlane);
    return up && up == pci;
}
static const char *answerPlanesOn(IOService *dc);
const char *nvwebAnswerPlanes(IOService *pci)
{
    if (gPlanesState == 1) return nullptr;
    IOService *dc = nullptr;
    OSDictionary *m = IOService::serviceMatching("NVDC");
    OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
    if (m) m->release();
    while (OSObject *o = it && !dc ? it->getNextObject() : nullptr) {
        IOService *s = OSDynamicCast(IOService, o);
        if (s && s->metaCast("NVDC") && under(s, pci)) { dc = s; dc->retain(); }
    }
    if (it) it->release();
    if (!dc) { gPlanesState = -1; return "NVIDIA's device-control service is not there"; }
    return answerPlanesOn(dc);
}
static const char *answerPlanesOn(IOService *dc)      // takes over a reference
{
    if (gPlanesState == 1) { dc->release(); return nullptr; }
    void **vt = *(void ***)dc;
    // the distances between NVIDIA's own methods identify the one version of the driver these positions were read from
    const intptr_t start = (intptr_t)vt[kSlotStart], v = (intptr_t)vt[kSlotVendor];
    if ((intptr_t)vt[kSlotStop] - start != 0xb0 || (intptr_t)vt[kSlotClient] - v != 0x72 || v - start != 0x33e) {
        gPlanesState = -2; dc->release(); return "NVIDIA's driver is another version than expected";
    }
    void **mine = (void **)IOMalloc((kSlots + 2) * sizeof(void *));
    if (!mine) { gPlanesState = -3; dc->release(); return "no memory"; }
    bcopy(vt - 2, mine, (kSlots + 2) * sizeof(void *));
    gAgdcNext = (AgdcFn)vt[kSlotVendor];
    mine[2 + kSlotVendor] = (void *)&agdcHook;
    __asm__ __volatile__("sfence" ::: "memory");
    *(void **volatile *)dc = mine + 2;      // dc stays retained: the service and this kext live until the next restart
    gPlanesState = 1;
    return nullptr;
}

// ---- light an output again ------------------------------------------------------------------------------------------
// With transactions macOS puts the colour table (gamma) into the frame it hands to the accelerator, and IOFramebuffer no
// longer loads one. NVIDIA's driver still expects it, and an output that was off (cable out, sleep) may come back with an
// empty table: everything black, the cursor too. So a straight table is loaded whenever an output comes back.
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/thread_call.h>
int gRelightAuto = 1, gRelit, gRelightEvents, gRelightLast;
static struct Light { IOFramebuffer *fb; unsigned head; thread_call_t soon, late; IONotifier *note; } gLight[NVWEB_HEADS];

struct Relight { IOFramebuffer *fb; int step; IOReturn r; };
static IOReturn relightGated(OSObject *, void *a0, void *, void *, void *)
{
    Relight *q = (Relight *)a0;
    q->r = kIOReturnUnsupported;
    if (q->step == 1) {
        OSNumber *c = OSDynamicCast(OSNumber, q->fb->getProperty("IOFBGammaCount")), *w = OSDynamicCast(OSNumber, q->fb->getProperty("IOFBGammaWidth")),
                 *h = OSDynamicCast(OSNumber, q->fb->getProperty("IOFBGammaHeaderSize"));
        const uint32_t n = c ? c->unsigned32BitValue() : 0, bits = w ? w->unsigned32BitValue() : 0, head = h ? h->unsigned32BitValue() : 0;
        if (n < 2 || n > 4096 || bits <= 8 || bits > 16 || head != 12) return kIOReturnSuccess;
        const size_t len = head + 3 * n * sizeof(uint16_t);
        uint8_t *t = (uint8_t *)IOMalloc(len);
        if (!t) { q->r = kIOReturnNoMemory; return kIOReturnSuccess; }
        bzero(t, head);
        uint16_t *v = (uint16_t *)(t + head);
        for (uint32_t ch = 0; ch < 3; ch++) for (uint32_t i = 0; i < n; i++) *v++ = (uint16_t)((uint64_t)i * ((1u << bits) - 1) / (n - 1));
        q->r = q->fb->setGammaTable(3, n, bits, t);
        IOFree(t, len);
    } else if (q->step == 4) {
        // macOS need not send the pointer again after the screen was turned
        TurnHead *t = turnOf(q->fb);
        if (t && t->haveImage && t->imageFlags != t->now) q->r = q->fb->setCursorImage(t->image);
    } else if (q->step == 2 || q->step == 3) {
        // the outputs' sync signals: 2 = off, 3 = on (mask in the high byte)
        const uintptr_t all = kIOHSyncDisable | kIOVSyncDisable | kIOCSyncDisable;
        q->r = q->fb->setAttributeForConnection(0, kConnectionSyncEnable, (all << 8) | (q->step == 2 ? all : 0));
    }
    return kIOReturnSuccess;
}
static IOReturn relight(IOFramebuffer *fb, int step)
{
    Relight q = { fb, step, kIOReturnNotReady };
    IOWorkLoop *wl = fb->getWorkLoop();
    if (wl) wl->runAction(relightGated, fb, &q);
    return q.r;
}
static void relightCall(void *p, void *)
{
    Light *l = (Light *)p; NVWebScan s;
    if (!l->fb) return;
    newEpoch(l->head);
    if (!gRelightAuto) return;
    nvwebRefresh(l->fb, l->head);
    if (!nvwebScan(l->head, &s)) return;
    gRelightLast = relight(l->fb, 1);
    relight(l->fb, 4);
    const int n = OSAddAtomic(1, (volatile SInt32 *)&gRelit);
    if (n < 40 || gRelightLast) IOLog("NVAccel: relight: output %u, colour table loaded -> 0x%x (%d)\n", l->head, gRelightLast, n + 1);
}
static void later(thread_call_t c, uint32_t ms)
{
    uint64_t when = 0;
    if (!c) return;
    clock_interval_to_deadline(ms, kMillisecondScale, &when);
    thread_call_enter_delayed(c, when);
}
// Called with the framebuffer's gate held: only notes the event and leaves the work to a thread.
static IOReturn lightEvent(OSObject *, void *ref, IOFramebuffer *, IOIndex event, void *info)
{
    Light *l = (Light *)ref;
    newEpoch(l->head);
    if (event == kIOFBNotifyDisplayModeDidChange || event == kIOFBNotifyDidWake || event == kIOFBNotifyDidPowerOn || event == kIOFBNotifyOnlineChange) {
        if (OSAddAtomic(1, (volatile SInt32 *)&gRelightEvents) < 400) IOLog("NVAccel: relight: output %u event %d (%d)\n", l->head, (int)event, (int)(uintptr_t)info);
        later(l->soon, 300); later(l->late, 2500);
    }
    return kIOReturnSuccess;
}
void nvwebWatch(IOService *svc, unsigned head)
{
    if (head >= NVWEB_HEADS || !nvwebIsNvda(svc) || gLight[head].fb) return;
    Light *l = &gLight[head];
    l->fb = (IOFramebuffer *)svc; l->head = head;
    l->soon = thread_call_allocate(relightCall, l); l->late = thread_call_allocate(relightCall, l);
    l->note = l->fb->addFramebufferNotificationWithOptions(lightEvent, svc, l, kIOFBNotifyGroupID_ThirdParty, 0,
        kIOFBNotifyEvent_DisplayModeChange | kIOFBNotifyEvent_SleepWake | kIOFBNotifyEvent_PowerOnOff | kIOFBNotifyEvent_OnlineChange);
    if (!l->note) IOLog("NVAccel: relight: output %u cannot be watched\n", head);
}
// By hand (debug.nvaccel_relight): 1 = colour table, 2 = sync signals off and on, on every output with a picture.
void nvwebRelight(int how)
{
    for (unsigned i = 0; i < NVWEB_HEADS; i++) {
        NVWebScan s;
        if (!gLight[i].fb) continue;
        nvwebRefresh(gLight[i].fb, i);
        if (!nvwebScan(i, &s)) continue;
        IOReturn a = kIOReturnUnsupported, b = 0;
        if (how == 1) a = relight(gLight[i].fb, 1);
        if (how == 2) { a = relight(gLight[i].fb, 2); IOSleep(1500); b = relight(gLight[i].fb, 3); }
        gRelightLast = a ? a : b;
        IOLog("NVAccel: relight: output %u by hand, way %d -> 0x%x 0x%x\n", i, how, a, b);
    }
}
// What the card's display part is set to, for comparing a lit output with a black one. Reading only; the places are the
// ones the nouveau driver prints for this generation: outputs, heads, and the state of the display channels.
OSData *nvwebRegisters(IOService *svc)
{
    static const struct { uint32_t at, len; } kPart[] = { { 0x610000, 0x100 }, { 0x612000, 0x40 }, { 0x616000, 0x1000 }, { 0x61c000, 0x2000 },
                                                          { 0x640000, 0xa00 }, { 0x660000, 0xa00 }, { 0x661000, 0x400 } };
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, svc);
    IOMemoryMap *m = pci ? pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0) : nullptr;
    if (!m) return nullptr;
    OSData *d = m->getLength() >= 0x700000 ? OSData::withCapacity(0x6000) : nullptr;
    volatile const uint32_t *r = (volatile const uint32_t *)m->getVirtualAddress();
    const bool awake = d && r[0] != 0xffffffffu && (r[0] >> 20) == 0x137;      // GP107, and its registers answer
    for (unsigned i = 0; awake && i < sizeof kPart / sizeof kPart[0]; i++) {
        d->appendBytes(&kPart[i], sizeof kPart[i]);
        for (uint32_t o = 0; o < kPart[i].len; o += 4) { const uint32_t v = r[(kPart[i].at + o) / 4]; d->appendBytes(&v, 4); }
    }
    if (d && !awake) { const uint32_t v = r[0]; d->appendBytes(&v, 4); }
    m->release();
    return d;
}

// ---- rotation -------------------------------------------------------------------------------------------------------
typedef IOReturn (*DriverIOFn)(IOService *, UInt32, void *, UInt32, UInt32);
typedef bool (*ConvertFn)(IOFramebuffer *, void *, IOHardwareCursorDescriptor *, IOHardwareCursorInfo *);
static ConvertFn gConvertNext;
// macOS hands the pointer over upright; it goes to the card the way the picture lies.
static bool convertHook(IOFramebuffer *fb, void *image, IOHardwareCursorDescriptor *d, IOHardwareCursorInfo *i)
{
    const bool ok = gConvertNext(fb, image, d, i);
    TurnHead *t = ok ? turnOf(fb) : nullptr;
    if (!t || !d || !i || !i->hardwareCursorData) return ok;
    const uint32_t w = i->cursorWidth, h = i->cursorHeight, bytes = d->bitDepth / 8, flags = t->now;
    t->image = image; t->imageW = w; t->imageH = h; t->imageFlags = flags; t->haveImage = true;
    if (!flags || (bytes != 4 && bytes != 2) || !w || !h || w > 512 || h > 512) return ok;
    void *tmp = IOMalloc((size_t)w * h * bytes);
    if (!tmp) return ok;
    if (bytes == 4) turnImage((uint32_t *)i->hardwareCursorData, (uint32_t *)tmp, w, h, flags);
    else turnImage((uint16_t *)i->hardwareCursorData, (uint16_t *)tmp, w, h, flags);
    IOFree(tmp, (size_t)w * h * bytes);
    if (flags & kTurnSwap) {
        i->cursorWidth = h; i->cursorHeight = w;
        const UInt16 x = i->cursorHotSpotX; i->cursorHotSpotX = i->cursorHotSpotY; i->cursorHotSpotY = x;
    }
    if (flags & kTurnY) i->cursorHotSpotX = (UInt16)(i->cursorWidth - 1 - i->cursorHotSpotX);
    if (flags & kTurnX) i->cursorHotSpotY = (UInt16)(i->cursorHeight - 1 - i->cursorHotSpotY);
    return ok;
}
int nvwebTurnNow(unsigned head) { return head < NVWEB_HEADS && gTurn[head] ? (int)gTurn[head]->now : 0; }
enum { kNvConvert = 333, kNvGamma = 324, kNvAttr = 325, kNvValidate = 328, kNvDriverIO = 350, kNvSlots = 395 };
static DriverIOFn gDriverIONext;
static void **gTurnTable;
static IOReturn driverIOHook(IOService *me, UInt32 id, void *contents, UInt32 command, UInt32 kind)
{
    if ((command == kCmdControl || command == kCmdStatus) && !nvwebOpened(me)) return kIOReturnNotReady;
    if (command == kCmdControl && contents && ((TurnPB *)contents)->code == kCsSwitchMode)
        for (unsigned i = 0; i < NVWEB_HEADS; i++) if (gTurnFb[i] == me) newEpoch(i);
    return turnIO(turnOf(me), command, (TurnPB *)contents, [&]() -> int { return gDriverIONext(me, id, contents, command, kind); });
}
static IOReturn turnGated(OSObject *, void *a0, void *, void *, void *)
{
    IOFramebuffer *fb = (IOFramebuffer *)a0;
    __asm__ __volatile__("sfence" ::: "memory");
    *(void **volatile *)fb = gTurnTable + 2;
    // what the driver would have published had it been asked now; not open yet: it will be asked, through the new table
    if (!nvwebOpened(fb)) return kIOReturnSuccess;
    if (OSData *d = OSDynamicCast(OSData, fb->getProperty("IOFBScalerInfo"))) if (d->getLength() == sizeof(TurnInfo)) {
        TurnInfo i; bcopy(d->getBytesNoCopy(), &i, sizeof i); i.features |= kCanTurn;
        fb->setProperty("IOFBScalerInfo", &i, sizeof i);
    }
    OSNumber *o = OSDynamicCast(OSNumber, fb->getProperty("IOFBProbeOptions"));
    fb->setProperty("IOFBProbeOptions", (o ? o->unsigned32BitValue() : 1u) | 0x400u, 32);
    return kIOReturnSuccess;
}
void nvwebTurn(IOService *svc, unsigned head)
{
    if (head >= NVWEB_HEADS || !nvwebIsNvda(svc) || gTurnFb[head]) return;
    void **vt = *(void ***)svc;
    if (!gTurnTable) {
        const intptr_t io = (intptr_t)vt[kNvDriverIO];
        // the distances between NVIDIA's own methods identify the one version of the driver these positions were read from
        if ((intptr_t)vt[kNvGamma] - io != 0x221e || (intptr_t)vt[kNvAttr] - io != 0x1d80 || (intptr_t)vt[kNvValidate] - io != 0x1b0c) {
            gTurnState = -2; IOLog("NVAccel: rotation: NVIDIA's driver is another version than expected\n"); return;
        }
        void **mine = (void **)IOMalloc((kNvSlots + 2) * sizeof(void *));
        if (!mine) { gTurnState = -3; return; }
        bcopy(vt - 2, mine, (kNvSlots + 2) * sizeof(void *));
        gDriverIONext = (DriverIOFn)vt[kNvDriverIO];
        mine[2 + kNvDriverIO] = (void *)&driverIOHook;
        gConvertNext = (ConvertFn)vt[kNvConvert];
        mine[2 + kNvConvert] = (void *)&convertHook;
        gTurnTable = mine;
    } else if (vt[kNvDriverIO] != (void *)gDriverIONext) { gTurnState = -4; return; }
    TurnHead *t = (TurnHead *)IOMalloc(sizeof *t);
    IOWorkLoop *wl = svc->getWorkLoop();
    if (!t || !wl) { if (t) IOFree(t, sizeof *t); gTurnState = -3; return; }
    bzero(t, sizeof *t);
    gTurn[head] = t; gTurnFb[head] = (IOFramebuffer *)svc;
    wl->runAction(turnGated, svc, svc);
    gTurnState = 1;
    if (!head) IOLog("NVAccel: rotation: offered to macOS\n");
}

// ---- before WindowServer --------------------------------------------------------------------------------------------
// macOS opens the outputs once, and what is missing then (the accelerator, the plane answer, rotation) is only looked for
// again by a new WindowServer. So this kext has a small service of its own that macOS starts with the other kexts, a few
// seconds before WindowServer: it puts the new method tables in place the moment an output appears, which is before any
// program can see it, and creates the accelerator as soon as all of them are there.
//
// It does so only when the file kArm says 0, and writes 1 to it first. The start script writes 0 again when the screens
// work, so a start that ends in a crash or a hang is followed by one without this. NMTrust must be there too: starting the
// Mac without the USB stick leaves everything off.
#include <sys/sysctl.h>
#include <sys/vnode.h>
#include <sys/fcntl.h>
#include <sys/mount.h>
extern "C" int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
static const char kArm[] = "/System/Volumes/Data/Library/NullMoth/gtx1050/early";
static int gEarly;      // 1 = the accelerator was there before macOS opened an output, 2 = after, <0 = not started, why
SYSCTL_INT(_debug, OID_AUTO, nvaccel_early, CTLFLAG_RD | CTLFLAG_LOCKED, &gEarly, 0,
           "1 = started before WindowServer opened the outputs, 2 = a little late, -1 no NMTrust, -2 other macOS, -3 not armed, -4 no list of files, -5 no outputs, -6 the accelerator refused");
static struct { IOService *fb[NVWEB_HEADS]; unsigned n; uint64_t last; IOPCIDevice *pci; IONotifier *fbs, *dcs; } gE;

static int number(const char *name)
{
    int v = 0; size_t n = sizeof v;
    return sysctlbyname(name, &v, &n, nullptr, 0) || n != sizeof v ? 0 : v;
}
// Reads the first letter of the file (to = 0), or replaces it and waits until it is on the disk.
static int armFile(char to)
{
    vfs_context_t c = vfs_context_create(nullptr);
    vnode_t v = nullptr;
    char got = 0; int left = 0;
    int r = c ? vnode_open(kArm, to ? FWRITE : FREAD, 0, 0, &v, c) : ENOMEM;
    if (!r) {
        char *b = to ? &to : &got;
        r = vnode_isreg(v) ? vn_rdwr(to ? UIO_WRITE : UIO_READ, v, b, 1, 0, UIO_SYSSPACE, IO_SYNC | IO_NOAUTH, vfs_context_ucred(c), &left, vfs_context_proc(c)) : EINVAL;
        if (!r && to) r = VNOP_FSYNC(v, MNT_WAIT, c);
        vnode_close(v, to ? FWRITE : 0, c);
    }
    if (c) vfs_context_rele(c);
    return r || left ? -1 : to ? 0 : (int)(unsigned char)got;
}
static bool fbAppeared(void *, void *, IOService *s, IONotifier *)
{
    if (gEarly || !nvwebIsNvda(s)) return true;
    OSNumber *ix = OSDynamicCast(OSNumber, s->getProperty("IOFBDependentIndex"));
    const unsigned head = ix ? ix->unsigned32BitValue() : NVWEB_HEADS;
    if (head >= NVWEB_HEADS || !OSCompareAndSwapPtr(nullptr, s, (void *volatile *)&gE.fb[head])) return true;
    s->retain();
    nvwebTurn(s, head);
    gE.last = mach_absolute_time();
    OSAddAtomic(1, (volatile SInt32 *)&gE.n);
    return true;
}
static bool dcAppeared(void *, void *, IOService *s, IONotifier *)
{
    if (gPlanesState == 1 || !s || !s->metaCast("NVDC") || !gE.pci || !under(s, gE.pci)) return true;
    s->retain();
    const char *no = answerPlanesOn(s);
    IOLog("NVAccel: early: device control is here, planes: %s\n", no ? no : "answered from the first question on");
    return true;
}
static bool listThere()     // the fingerprints of the Metal files (NMTrustList.kext), without which WindowServer may not load them
{
    IOService *res = IOService::getResourceService();
    OSIterator *it = res ? res->getChildIterator(gIOServicePlane) : nullptr;
    bool yes = false;
    while (OSObject *o = it && !yes ? it->getNextObject() : nullptr) {
        IORegistryEntry *e = OSDynamicCast(IORegistryEntry, o);
        OSArray *a = e && e->getProperty("NMTrustList") == kOSBooleanTrue ? OSDynamicCast(OSArray, e->getProperty("NMTrustCDHashes")) : nullptr;
        yes = a && a->getCount() >= 5;
    }
    if (it) it->release();
    return yes;
}
static bool accelerate(IOPCIDevice *pci)     // what the bridge does when root asks for it
{
    OSObject *o = OSMetaClass::allocClassWithName("NVAccel");
    IOService *a = OSDynamicCast(IOService, o);
    OSDictionary *d = a ? OSDictionary::withCapacity(8) : nullptr;
    static const char *const kv[][2] = {
        { "IOClass", "NVAccel" }, { "CFBundleIdentifier", "com.nullmoth.NVAccel" }, { "IOProviderClass", "IOPCIDevice" },
        { "IOMatchCategory", "IOAccelerator" }, { "MetalPluginClassName", "NVMTLDevice" },
        { "MetalPluginName", "../../../Library/GPUBundles/NVMTLDriver" },
    };
    for (unsigned i = 0; d && i < sizeof kv / sizeof kv[0]; i++)
        if (OSString *v = OSString::withCString(kv[i][1])) { d->setObject(kv[i][0], v); v->release(); }
    if (d) d->setObject("NVAccelAttachScreens", kOSBooleanTrue);
    pci->setProperty("nvrm-claimed", kOSBooleanTrue);
    SInt32 score = 0; bool ok = false;
    if (d && a->init(d) && a->attach(pci)) {
        ok = a->probe(pci, &score) && a->start(pci);
        if (!ok) a->detach(pci);
    }
    if (d) d->release();
    if (o) o->release();       // the registry holds it from here on
    return ok;
}
static void earlyRun(void *, void *)
{
    const uint64_t begun = mach_absolute_time();
    uint64_t end = 0, settle = 0, ns = 0;
    clock_interval_to_deadline(30, kSecondScale, &end);
    nanoseconds_to_absolutetime(300000000ull, &settle);
    bool list = false;
    for (;;) {
        list = list || listThere();
        const uint64_t now = mach_absolute_time();
        bool visible = gE.n > 0;
        for (unsigned i = 0; i < NVWEB_HEADS; i++) if (gE.fb[i] && !(gE.fb[i]->getState() & kIOServiceRegisteredState)) visible = false;
        if (list && visible && (gE.n >= NVWEB_HEADS || now - gE.last > settle)) break;
        if (now >= end) { gEarly = !list ? -4 : -5; IOLog("NVAccel: early: gave up, %s\n", !list ? "no list of files" : "no outputs"); armFile('0'); return; }
        IOSleep(10);
    }
    IORegistryEntry *up = nullptr; bool opened = false;
    for (unsigned i = 0; i < NVWEB_HEADS; i++) if (gE.fb[i]) { if (!up) up = gE.fb[i]; if (nvwebOpened(gE.fb[i])) opened = true; }
    while (up && !OSDynamicCast(IOPCIDevice, up)) up = up->getParentEntry(gIOServicePlane);
    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, up);
    if (!pci) { gEarly = -5; armFile('0'); return; }
    pci->retain(); gE.pci = pci;
    OSDictionary *m = IOService::serviceMatching("NVDC");
    if (m) { gE.dcs = IOService::addMatchingNotification(gIOFirstPublishNotification, m, dcAppeared, &gE, nullptr, 10000); m->release(); }
    OSDictionary *mine = IOService::serviceMatching("NVAccel");
    OSObject *there = mine ? IOService::copyMatchingService(mine) : nullptr;      // already started by hand
    if (mine) mine->release();
    const bool ok = there || accelerate(pci);
    if (there) there->release();
    absolutetime_to_nanoseconds(mach_absolute_time() - begun, &ns);
    gEarly = !ok ? -6 : opened ? 2 : 1;
    IOLog("NVAccel: early: %s, %u outputs, %llu ms after the first look%s\n", ok ? "accelerator started" : "the accelerator refused", gE.n, ns / 1000000,
          opened ? ", but macOS had already opened one" : "");
}
class NVAccelEarly : public IOService {
    OSDeclareDefaultStructors(NVAccelEarly)
public:
    bool start(IOService *provider) override;
};
OSDefineMetaClassAndStructors(NVAccelEarly, IOService)
bool NVAccelEarly::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    static SInt32 once;
    if (!OSCompareAndSwap(0, 1, &once)) return true;
    sysctl_register_oid(&sysctl__debug_nvaccel_early);
    char os[32] = {}; size_t n = sizeof os;
    const char *why = nullptr; int off = 0;
    if (number("debug.nmtrust_routed") != 2) { gEarly = -1; why = "started without NMTrust"; }
    else if (sysctlbyname("kern.osversion", os, &n, nullptr, 0) || strncmp(os, "23J126", sizeof os)) { gEarly = -2; why = "another macOS"; }
    else if ((PE_parse_boot_argn("nvearly", &off, sizeof off) && !off) || armFile(0) != '0' || armFile('1')) { gEarly = -3; why = "not armed"; }
    if (why) { IOLog("NVAccel: early: off, %s\n", why); return true; }
    IOLog("NVAccel: early: waiting for the outputs\n");
    OSDictionary *m = serviceMatching("NVDA");
    if (m) { gE.fbs = addMatchingNotification(gIOFirstPublishNotification, m, fbAppeared, &gE, nullptr, 10000); m->release(); }
    thread_call_t c = thread_call_allocate(earlyRun, nullptr);
    if (c) thread_call_enter(c);
    return true;
}
