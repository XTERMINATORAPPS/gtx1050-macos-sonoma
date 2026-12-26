// Copyright (c) 2026 NullMoth Systems. SPDX-License-Identifier: GPL-3.0-only
// From github.com/nullmoth/nvidia-macos-driver (kexts/NVRMLegacy). Changed 2026-12 for macOS 14 and GTX 1050:
//   - attaches to IOResources and checks the RM when a program connects, so it can never hold up NVIDIA's own start;
//   - offers the RM's older memory calls too (classes 0x70, 0x3e, 0x40 and context DMAs), the ones NVIDIA's driver uses;
//   - objects and CPU mappings are kept in hash lists instead of small fixed tables, and a mapping may have any number
//     of physical pieces (system memory for a real program is scattered over thousands of pages);
//   - GPFIFO_SCHEDULE is passed with the 1-byte block this RM knows (newer headers have 3 bytes).
//
// NVRMLegacy: runs the NullMoth Vulkan/Metal stack on GeForce cards that the open NVIDIA kernel driver does not
// support (Kepler, Maxwell, Pascal), on top of NVIDIA's own Resource Manager from the 387.10.10.10.40.140 web driver.
//
// NVDAResmanWeb.kext exports the RM API to other kexts (NvRmAlloc, NvRmControl, NvRmMapMemory, ...). Each export is a
// thin wrapper that fills the classic NVOS parameter block and calls the RM dispatcher with the same function numbers
// the Linux escapes use, so the requests our userland driver already sends map onto them one to one.
//
// This kext gives userland the same connection contract as NVRM.kext (selectors 0-3 and 6, escape payloads,
// clientMemoryForType for mappings), so the userland driver needs no second transport.
//
// Security: the RM trusts every pointer a kernel caller hands it. Userland pointers therefore never reach it:
//   - controls and object classes are allow-listed, and only pointer-free parameter blocks pass through;
//   - the few requests that carry pointers (V1 list controls, host memory import) are rebuilt here with kernel buffers;
//   - each connection may only use RM clients it created itself;
//   - CPU mappings are made into the caller's task here and torn down here (redirected, then unmapped) before the
//     RM mapping or the memory object behind them is released, so no user mapping outlives its pages.

#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/OSAtomic.h>
#include <sys/proc.h>
#include <sys/kauth.h>
#include <pexpert/pexpert.h>
#include "nvrml_policy.h"

extern "C" {
#include "nvtypes.h"
#include "nvos.h"
#include "nvstatus.h"
#include "nv_escape.h"
#include "nv-ioctl.h"
#include "nv-unix-nvos-params-wrappers.h"
#include "class/cl0000.h"
#include "class/cl0080.h"
#include "class/cl2080.h"
#include "class/cl0071.h"
#include "alloc/alloc_channel.h"
#include "ctrl/ctrl0000/ctrl0000gpu.h"
#include "ctrl/ctrl0080/ctrl0080gpu.h"
#include "ctrl/ctrl0080/ctrl0080gr.h"
#include "ctrl/ctrl2080/ctrl2080fb.h"
#include "ctrl/ctrl2080/ctrl2080gpu.h"
#include "ctrl/ctrl2080/ctrl2080gr.h"
#include "ctrl/ctrl2080/ctrl2080mc.h"
#include "ctrl/ctrl2080/ctrl2080perf.h"
#include "ctrl/ctrl2080/ctrl2080tmr.h"
#include "ctrl/ctrl0080/ctrl0080fifo.h"
#include "ctrl/ctrl906f.h"
#include "ctrl/ctrla06f.h"
#include "nvweb_screen.h"

// The exports of com.nvidia.web.NVDAResmanWeb (387.10.10.10.40.140). Argument order read from each wrapper's
// prologue, where it stores its arguments into the NVOS block it passes to the dispatcher.
NvU32 NvRmAllocRoot(NvU32 *phClient);
NvU32 NvRmAlloc(NvU32 hClient, NvU32 hParent, NvU32 hObject, NvU32 hClass, void *pAllocParms);
NvU32 NvRmAllocMemory64(NvU32 hClient, NvU32 hParent, NvU32 hMemory, NvU32 hClass, NvU32 flags,
                        void **ppAddress, NvU64 *pLimit);
NvU32 NvRmFree(NvU32 hClient, NvU32 hParent, NvU32 hObject);
NvU32 NvRmControl(NvU32 hClient, NvU32 hObject, NvU32 cmd, void *pParams, NvU32 paramsSize);
NvU32 NvRmMapMemory(NvU32 hClient, NvU32 hDevice, NvU32 hMemory, NvU64 offset, NvU64 length,
                    void **ppLinearAddress, NvU32 flags);
NvU32 NvRmUnmapMemory(NvU32 hClient, NvU32 hDevice, NvU32 hMemory, void *pLinearAddress, NvU32 flags);
NvU32 NvRmMapMemoryDma(NvU32 hClient, NvU32 hDevice, NvU32 hDma, NvU32 hMemory, NvU64 offset, NvU64 length,
                       NvU32 flags, NvU64 *pDmaOffset);
NvU32 NvRmUnmapMemoryDma(NvU32 hClient, NvU32 hDevice, NvU32 hDma, NvU32 hMemory, NvU32 flags, NvU64 dmaOffset);
NvU32 NvRmDupObject(NvU32 hClient, NvU32 hParent, NvU32 hObjectDest, NvU32 hClientSrc, NvU32 hObjectSrc,
                    NvU32 flags);
NvU32 NvRmIsInitialized(void);
NvU32 NvRmAllocContextDma2(NvU32 hClient, NvU32 hDma, NvU32 hClass, NvU32 flags, NvU32 hMemory, NvU64 offset, NvU64 limit);

extern struct pmap *kernel_pmap;
ppnum_t pmap_find_phys(struct pmap *map, addr64_t va);
}

// IOMallocZero is missing from some SDKs' public headers.
static void *bridgeAlloc(vm_size_t n) { void *p = IOMalloc(n); if (p) bzero(p, n); return p; }

#define LOG(fmt, ...) IOLog("NVRMLegacy: " fmt "\n", ##__VA_ARGS__)

static_assert(DRF_SHIFTMASK(NVOS04_FLAGS_PRIVILEGED_CHANNEL) == kNvrmlChanPrivileged, "nvrml_policy.h flag bit");
static_assert(DRF_SHIFTMASK(NVOS04_FLAGS_CHANNEL_DENY_PHYSICAL_MODE_CE) == kNvrmlChanDenyPhysCE, "nvrml_policy.h flag bit");
// boot-arg nvrmlchan: channels for accounts other than root and the window server (nvrml_channel_admit). Read once at start.
static uint32_t gChanValve = 0;

// Connection types, as the userland driver opens them: 0 = control node, 1 = device node.
enum { kTypeCtl = 0, kTypeDev = 1 };
enum { kMaxClients = 16, kMaxMaps = 65536, kMaxObjs = 262144, kBuckets = 1024, kMaxHostMem = 256 };
static inline unsigned bucketOf(NvU32 h) { return (h ^ (h >> 10) ^ (h >> 20)) & (kBuckets - 1); }
// The connection, mapping and import tables are shared by every process. Without a reserve one ordinary process could
// fill each of them and leave the window server unable to open a connection or map anything. Callers with uid >= 500
// may use at most three quarters of each table, and one such process at most kConnsPerPid connections; system
// accounts (root, _windowserver) may use all of it. The same split NVRM.kext's client table uses.
enum { kConnSlots = 512, kConnsPerPid = 64 };
static inline bool userShareFull(unsigned used, unsigned total) { return used >= total - total / 4; }

class NVRMLegacy;

// One host-memory import: user pages wired and mapped into the kernel for the RM, released on free or close.
struct HostMem { NvU32 hClient, hMemory; IOMemoryDescriptor *md; IOMemoryMap *map; };
// One CPU mapping the RM made: the user sees only `cookie`.
struct MapRec { MapRec *next; NvU64 cookie; NvU32 hClient, hDevice, hMemory; void *kva; NvU64 len;
                IOMemoryDescriptor *md; IOMemoryMap *umap; };

class NVRMLegacyClient : public IOUserClient {
    OSDeclareDefaultStructors(NVRMLegacyClient)
public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties) override;
    bool start(IOService *provider) override;
    IOReturn clientClose(void) override;
    void free(void) override;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *dispatch,
                            OSObject *target, void *reference) override;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;

    static IOReturn sGo(OSObject *, void *, IOExternalMethodArguments *);
    static IOReturn sEsc(OSObject *, void *, IOExternalMethodArguments *);
    static IOReturn sGetFd(OSObject *, void *, IOExternalMethodArguments *);
    static IOReturn sBindFd(OSObject *, void *, IOExternalMethodArguments *);
    static IOReturn sUnsupported(OSObject *, void *, IOExternalMethodArguments *);
    // NVAccel (the Metal accelerator) creates connections through nvNewAccelClient and attaches them to one of its own
    // carrier services, so the owner is set by the creator rather than taken from the provider.
    void setOwner(NVRMLegacy *o) { fOwner = o; }

    task_t fTask = nullptr;
    int fPid = 0;
    bool fSystem = false;        // uid < 500 when the connection was opened (root, _windowserver)
    uint32_t fUid = ~0u;         // the opener's uid, for the channel policy (nvrml_policy.h)
    int fBound = -1;
    UInt32 fType = kTypeCtl;
    NVRMLegacy *fOwner = nullptr;
    IOLock *fLock = nullptr;
    volatile UInt32 fClosed = 0;

    // RM clients this connection created; nothing else may be named in its requests.
    NvU32 fClients[kMaxClients] = {};
    // Class of every object this connection allocated successfully. A free stays narrow (only that object's own
    // mappings) when the handle is positively known to be a leaf class; anything else - client, device, subdevice,
    // or a handle not in this table - tears down all of the client's mappings first (fail safe).
    // Held in hash lists by handle; `kids` counts the recorded children, so freeing a childless object is one lookup.
    struct Obj { Obj *next; NvU32 hClient, h, parent, cls, kids; };
    Obj *fObjs[kBuckets] = {};
    unsigned fObjCount = 0;
    Obj *findObj(NvU32 c, NvU32 h) const {
        for (Obj *o = fObjs[bucketOf(h)]; o; o = o->next) if (o->hClient == c && o->h == h) return o;
        return nullptr;
    }
    bool hasRoom() const { return fObjCount < kMaxObjs; }
    void removeObj(Obj *o) {
        if (o->parent != o->h) if (Obj *p = findObj(o->hClient, o->parent)) if (p->kids) p->kids--;
        for (Obj **at = &fObjs[bucketOf(o->h)]; *at; at = &(*at)->next) if (*at == o) { *at = o->next; break; }
        IOFree(o, sizeof *o); fObjCount--;
    }
    // A handle number recorded again (the RM reused it) replaces the old record.
    bool recordObj(NvU32 c, NvU32 h, NvU32 parent, NvU32 cls) {
        if (Obj *old = findObj(c, h)) dropObjs(old->hClient, old->h);
        Obj *o = (Obj *)IOMalloc(sizeof *o);
        if (!o) return false;   // an unrecorded object is treated as a container when it is freed: safe, only slower
        *o = Obj{ fObjs[bucketOf(h)], c, h, parent, cls, 0 };
        fObjs[bucketOf(h)] = o; fObjCount++;
        if (Obj *p = findObj(c, parent)) p->kids++;
        return true;
    }
    // Drops h and every record that descends from it (h == 0: the whole client), so no stale child record can
    // later make a free of a reused handle number look narrow.
    void dropObjs(NvU32 c, NvU32 h) {
        Obj *top = h ? findObj(c, h) : nullptr;
        if (h && !top) return;
        if (top && !top->kids) { removeObj(top); return; }
        if (top) removeObj(top);
        // Orphans (parent no longer recorded) are swept until none is left; the RM client itself counts as recorded.
        for (bool more = true; more; ) {
            more = false;
            for (unsigned b = 0; b < kBuckets; b++)
                for (Obj *o = fObjs[b], *n; o; o = n) {
                    n = o->next;
                    if (o->hClient != c) continue;
                    if (h && (o->parent == c || o->parent == 0 || findObj(c, o->parent))) continue;
                    removeObj(o); more = true;
                }
        }
    }
    // Narrow only when the object is recorded, has no children and is not a device or subdevice.
    bool isLeaf(NvU32 c, NvU32 h) const {
        const Obj *o = findObj(c, h);
        return o && !o->kids && o->cls != 0x0080 && o->cls != 0x2080;
    }

    bool ownsClient(NvU32 h) const { if (!h) return false; for (NvU32 c : fClients) if (c == h) return true; return false; }
    bool addClient(NvU32 h) { for (NvU32 &c : fClients) if (!c) { c = h; return true; } return false; }
    void dropClient(NvU32 h) { for (NvU32 &c : fClients) if (c == h) c = 0; }
    IOReturn esc(uint32_t cmd, void *data, uint32_t size);
    IOReturn screen(NVWebScreen *q);
    bool fScreenOk = false;      // the window server itself
    NV_STATUS control(NVOS54_PARAMETERS *p, void *userParams);
    NV_STATUS alloc(NVOS21_PARAMETERS *p);
    NV_STATUS allocMemory(nv_ioctl_nvos02_parameters_with_fd *p);
    NV_STATUS mapMemory(nv_ioctl_nvos33_parameters_with_fd *p);
    NV_STATUS unmapMemory(NVOS34_PARAMETERS *p);
    void releaseHostMem(NvU32 hClient, NvU32 hMemory);
    void releaseMaps(NvU32 hClient, NvU32 hMemory);
    NV_STATUS endMap(MapRec *m, NvU32 flags);
};

class NVRMLegacy : public IOService {
    OSDeclareDefaultStructors(NVRMLegacy)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                           IOUserClient **handler) override;
    IOReturn callPlatformFunction(const OSSymbol *fn, bool wait, void *p1, void *p2, void *p3, void *p4) override;
    IOReturn setProperties(OSObject *properties) override;   // root: {"start-accelerator": true[, "screens": true]}
    IOPCIDevice *fPci = nullptr;
    IOReturn findCard(void);
    IOReturn startAccelerator(bool screens);
    volatile SInt32 fAccelTried = 0;
    IOLock *fLock = nullptr;
    NVRMLegacyClient *fConns[kConnSlots] = {};
    MapRec *fMaps[kBuckets] = {};   // hash lists by hMemory
    unsigned fMapCount = 0;
    HostMem fHost[kMaxHostMem] = {};
};

OSDefineMetaClassAndStructors(NVRMLegacy, IOService)
OSDefineMetaClassAndStructors(NVRMLegacyClient, IOUserClient)

// ---------------------------------------------------------------------------------------------------------------
// Service

bool NVRMLegacy::start(IOService *provider)
{
    if (!IOService::start(provider)) return false;
    fLock = IOLockAlloc();
    if (!fLock) return false;
    if (!PE_parse_boot_argn("nvrmlchan", &gChanValve, sizeof gChanValve)) gChanValve = 0;
    if (gChanValve) LOG("nvrmlchan=%u: GPU channels for every account (%s)", gChanValve,
                        gChanValve == 1 ? "physical-mode copies denied" : "the RM's own channel privilege");
    setName("NVRMLegacy");
    registerService();
    LOG("ready, waiting for a program");
    return true;
}

// The NVIDIA card NVIDIA's driver runs on. Looked up when a program connects, not at startup.
IOReturn NVRMLegacy::findCard(void)
{
    if (!NvRmIsInitialized()) { LOG("NVIDIA's RM is not running"); return kIOReturnNotReady; }
    IOReturn r = kIOReturnNoDevice;
    OSDictionary *match = serviceMatching("IOPCIDevice");
    OSIterator *it = match ? getMatchingServices(match) : nullptr;
    if (match) match->release();
    IOLockLock(fLock);
    if (fPci) r = kIOReturnSuccess;
    while (OSObject *o = (r != kIOReturnSuccess && it) ? it->getNextObject() : nullptr) {
        IOPCIDevice *d = OSDynamicCast(IOPCIDevice, o);
        if (!d) continue;
        OSData *v = OSDynamicCast(OSData, d->getProperty("vendor-id")), *c = OSDynamicCast(OSData, d->getProperty("class-code"));
        if (!v || v->getLength() < 4 || *(const uint32_t *)v->getBytesNoCopy() != 0x10de) continue;
        if (!c || c->getLength() < 4 || (*(const uint32_t *)c->getBytesNoCopy() >> 16) != 0x03) continue;
        d->retain(); fPci = d; r = kIOReturnSuccess;
    }
    IOLockUnlock(fLock);
    if (it) it->release();
    return r;
}

void NVRMLegacy::stop(IOService *provider)
{
    if (fPci) { fPci->release(); fPci = nullptr; }
    if (fLock) { IOLockFree(fLock); fLock = nullptr; }
    IOService::stop(provider);
}

IOReturn NVRMLegacy::newUserClient(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties,
                                   IOUserClient **handler)
{
    if (type != kTypeCtl && type != kTypeDev) return kIOReturnBadArgument;
    // nvrml_policy.h: no connection for ordinary accounts (mapping, allocation and control requests are passed to the
    // RM with kernel privilege and are not filtered per request yet)
    const uint32_t uid = kauth_getuid();
    if (!nvrml_client_admit(uid, gChanValve)) {
        static int logged; if (logged < 4) { logged++; LOG("connection refused for uid %u (boot-arg nvrmlchan not set)", uid); }
        return kIOReturnNotPermitted;
    }
    if (IOReturn found = findCard()) return found;
    NVRMLegacyClient *c = OSTypeAlloc(NVRMLegacyClient);
    if (!c) return kIOReturnNoMemory;
    if (!c->initWithTask(owningTask, securityID, type, properties) || !c->attach(this) || !c->start(this)) {
        c->detach(this); c->release(); return kIOReturnError;
    }
    *handler = c;
    return kIOReturnSuccess;
}

// NVAccel's requests. nvNewAccelClient vends the same connection newUserClient does; NVAccel attaches it to a carrier.
// The GPU-VA and surface-sharing calls NVRM.kext also serves are not offered.
IOReturn NVRMLegacy::callPlatformFunction(const OSSymbol *fn, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    if (fn && fn->isEqualTo("nvNewAccelClient")) {
        IOUserClient **out = (IOUserClient **)p3;
        const UInt32 type = (UInt32)(uintptr_t)p2;
        if (!out || !p1 || (type != kTypeCtl && type != kTypeDev)) return kIOReturnBadArgument;
        *out = nullptr;
        // the same rule as newUserClient: going through the accelerator must not let an ordinary account in
        if (!nvrml_client_admit(kauth_getuid(), gChanValve)) return kIOReturnNotPermitted;
        if (IOReturn found = findCard()) return found;
        NVRMLegacyClient *c = OSTypeAlloc(NVRMLegacyClient);
        if (!c) return kIOReturnNoMemory;
        c->setOwner(this);
        if (!c->initWithTask((task_t)p1, nullptr, type, nullptr)) { c->release(); return kIOReturnNoResources; }
        *out = c;
        return kIOReturnSuccess;
    }
    // Anything else (nvGpuVaAlloc/Map/Free, nvSurfShareRm, nvSurfPageoff, ...) gets IOService's answer: unsupported.
    return IOService::callPlatformFunction(fn, wait, p1, p2, p3, p4);
}

// Creates NVAccel (the Metal accelerator) on the card. Only root, only on request and only once per startup: nothing in
// NVAccel's property list matches a device, so a problem in it can never repeat at the next startup.
IOReturn NVRMLegacy::startAccelerator(bool screens)
{
    if (IOReturn found = findCard()) return found;
    if (!OSCompareAndSwap(0, 1, &fAccelTried)) return kIOReturnExclusiveAccess;
    IOReturn r = kIOReturnNotFound;
    OSObject *o = OSMetaClass::allocClassWithName("NVAccel");
    IOService *a = OSDynamicCast(IOService, o);
    if (!a) {
        if (o) o->release();
        LOG("NVAccel.kext is not loaded");
        fAccelTried = 0;   // nothing happened: may be asked again once the kext is loaded
        return r;
    }
    OSDictionary *d = OSDictionary::withCapacity(8);
    static const char *const kv[][2] = {
        { "IOClass", "NVAccel" }, { "CFBundleIdentifier", "com.nullmoth.NVAccel" }, { "IOProviderClass", "IOPCIDevice" },
        { "IOMatchCategory", "IOAccelerator" }, { "MetalPluginClassName", "NVMTLDevice" },
        { "MetalPluginName", "../../../Library/GPUBundles/NVMTLDriver" },
    };
    for (unsigned i = 0; d && i < sizeof kv / sizeof kv[0]; i++)
        if (OSString *v = OSString::withCString(kv[i][1])) { d->setObject(kv[i][0], v); v->release(); }
    if (d && screens) d->setObject("NVAccelAttachScreens", kOSBooleanTrue);   // give it NVIDIA's outputs too
    fPci->setProperty("nvrm-claimed", kOSBooleanTrue);
    SInt32 score = 0;
    r = kIOReturnError;
    if (d && a->init(d) && a->attach(fPci)) {
        if (a->probe(fPci, &score) && a->start(fPci)) r = kIOReturnSuccess;
        else a->detach(fPci);
    }
    LOG("accelerator %s", r == kIOReturnSuccess ? "started" : "did not start");
    if (d) d->release();
    a->release();   // the registry holds it from here on
    return r;
}

IOReturn NVRMLegacy::setProperties(OSObject *properties)
{
    if (kauth_getuid() != 0) return kIOReturnNotPrivileged;
    OSDictionary *d = OSDynamicCast(OSDictionary, properties);
    if (!d || d->getObject("start-accelerator") != kOSBooleanTrue) return kIOReturnUnsupported;
    return startAccelerator(d->getObject("screens") == kOSBooleanTrue);
}

// ---------------------------------------------------------------------------------------------------------------
// Connection

bool NVRMLegacyClient::initWithTask(task_t owningTask, void *securityID, UInt32 type, OSDictionary *properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) return false;
    fTask = owningTask; fType = type;
    fPid = proc_selfpid();
    fUid = kauth_getuid();
    fSystem = fUid < 500;
    fLock = IOLockAlloc();
    return fLock != nullptr;
}

bool NVRMLegacyClient::start(IOService *provider)
{
    if (!IOUserClient::start(provider)) return false;
    if (!fOwner) fOwner = OSDynamicCast(NVRMLegacy, provider);
    if (!fOwner) return false;
    IOLockLock(fOwner->fLock);
    bool placed = false;
    unsigned used = 0, mine = 0;
    for (NVRMLegacyClient *s : fOwner->fConns) if (s) { used++; if (s->fPid == fPid) mine++; }
    const bool overUser = !fSystem && (userShareFull(used, kConnSlots) || mine >= kConnsPerPid);
    if (!overUser)
        for (NVRMLegacyClient *&s : fOwner->fConns) if (!s) { s = this; placed = true; break; }
    IOLockUnlock(fOwner->fLock);
    if (overUser) LOG("connection refused for pid %d: %u of %u in use, %u held by it (rest kept for system accounts)",
                      fPid, used, (unsigned)kConnSlots, mine);
    else if (!placed) LOG("connection table full");
    return placed;
}

void NVRMLegacyClient::releaseHostMem(NvU32 hClient, NvU32 hMemory)
{
    for (HostMem &h : fOwner->fHost) {
        if (!h.md || h.hClient != hClient || (hMemory && h.hMemory != hMemory)) continue;
        if (h.map) h.map->release();
        h.md->complete(); h.md->release();
        h = HostMem{};
    }
}

// Tears down CPU mappings of one memory object (or of every object of a client when hMemory is 0): every user
// mapping of the pages is redirected away and unmapped first, then the RM's kernel mapping is released.
NV_STATUS NVRMLegacyClient::endMap(MapRec *m, NvU32 flags)
{
    if (m->md) m->md->redirect(nullptr, true);
    if (m->umap) { m->umap->unmap(); m->umap->release(); }
    if (m->md) m->md->release();
    NV_STATUS st = NvRmUnmapMemory(m->hClient, m->hDevice, m->hMemory, m->kva, flags);
    for (MapRec **at = &fOwner->fMaps[bucketOf(m->hMemory)]; *at; at = &(*at)->next) if (*at == m) { *at = m->next; break; }
    IOFree(m, sizeof *m); fOwner->fMapCount--;
    return st;
}

void NVRMLegacyClient::releaseMaps(NvU32 hClient, NvU32 hMemory)
{
    const unsigned first = hMemory ? bucketOf(hMemory) : 0, last = hMemory ? first : kBuckets - 1;
    for (unsigned b = first; b <= last; b++)
        for (MapRec *m = fOwner->fMaps[b], *n; m; m = n) {
            n = m->next;
            if (m->hClient == hClient && (!hMemory || m->hMemory == hMemory)) endMap(m, 0);
        }
}

IOReturn NVRMLegacyClient::clientClose(void)
{
    if (OSCompareAndSwap(0, 1, &fClosed) && fOwner) {
        IOLockLock(fOwner->fLock);
        // Freeing an RM client frees every object under it; drop its CPU mappings and host imports first.
        for (NvU32 &h : fClients) {
            if (!h) continue;
            releaseMaps(h, 0);
            releaseHostMem(h, 0);
            NvRmFree(h, h, h);
            dropObjs(h, 0);
            h = 0;
        }
        for (NVRMLegacyClient *&s : fOwner->fConns) if (s == this) s = nullptr;
        IOLockUnlock(fOwner->fLock);
    }
    terminate();
    return kIOReturnSuccess;
}

void NVRMLegacyClient::free(void)
{
    for (Obj *&b : fObjs) while (Obj *o = b) { b = o->next; IOFree(o, sizeof *o); }
    if (fLock) { IOLockFree(fLock); fLock = nullptr; }
    IOUserClient::free();
}

IOReturn NVRMLegacyClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                                          IOExternalMethodDispatch *dispatch, OSObject *target, void *reference)
{
    static const IOExternalMethodDispatch tbl[] = {
        { sGo, 1, 0, 0, 0 },
        { sEsc, 1, kIOUCVariableStructureSize, 0, kIOUCVariableStructureSize },
        { sGetFd, 0, 0, 1, 0 },
        { sBindFd, 1, 0, 0, 0 },
        { sUnsupported, 0, 0, 0, 0 },
        { sUnsupported, 0, 0, 0, 0 },
        // 6 = wait for an RM event. Not offered yet: the userland driver then polls its fences.
        { sUnsupported, 2, 0, 1, 0 },
    };
    if (selector >= sizeof tbl / sizeof tbl[0]) return kIOReturnBadArgument;
    IOExternalMethodDispatch d = tbl[selector];
    return IOUserClient::externalMethod(selector, args, &d, this, reference);
}

IOReturn NVRMLegacyClient::sUnsupported(OSObject *, void *, IOExternalMethodArguments *) { return kIOReturnUnsupported; }
// The GPU is brought up by NVIDIA's own kexts; there is nothing to start by hand.
IOReturn NVRMLegacyClient::sGo(OSObject *, void *, IOExternalMethodArguments *) { return kIOReturnSuccess; }

IOReturn NVRMLegacyClient::sGetFd(OSObject *target, void *, IOExternalMethodArguments *args)
{
    NVRMLegacyClient *me = OSDynamicCast(NVRMLegacyClient, target);
    if (!me) return kIOReturnNotAttached;
    args->scalarOutput[0] = (uint64_t)(int64_t)me->fBound;
    return kIOReturnSuccess;
}

IOReturn NVRMLegacyClient::sBindFd(OSObject *target, void *, IOExternalMethodArguments *args)
{
    NVRMLegacyClient *me = OSDynamicCast(NVRMLegacyClient, target);
    if (!me) return kIOReturnNotAttached;
    const int64_t v = (int64_t)args->scalarInput[0];
    if (v > 0x7FFFFFFFLL || v < -0x80000000LL) return kIOReturnBadArgument;
    IOLockLock(me->fOwner->fLock);
    me->fBound = (int)v;
    IOLockUnlock(me->fOwner->fLock);
    return kIOReturnSuccess;
}

IOReturn NVRMLegacyClient::sEsc(OSObject *target, void *, IOExternalMethodArguments *args)
{
    NVRMLegacyClient *me = OSDynamicCast(NVRMLegacyClient, target);
    if (!me || !me->fOwner) return kIOReturnNotAttached;
    uint32_t cmd = (uint32_t)args->scalarInput[0];
    uint32_t size = args->structureInputDescriptor ? (uint32_t)args->structureInputDescriptor->getLength()
                                                   : args->structureInputSize;
    if (size == 0 || size > 4096) return kIOReturnBadArgument;
    void *buf = bridgeAlloc(size);
    if (!buf) return kIOReturnNoMemory;
    if (args->structureInputDescriptor) {
        if (args->structureInputDescriptor->prepare() != kIOReturnSuccess) { IOFree(buf, size); return kIOReturnVMError; }
        args->structureInputDescriptor->readBytes(0, buf, size);
        args->structureInputDescriptor->complete();
    } else bcopy(args->structureInput, buf, size);
    IOReturn r = me->esc(cmd, buf, size);
    if (args->structureOutputDescriptor) {
        if (args->structureOutputDescriptor->prepare() == kIOReturnSuccess) {
            args->structureOutputDescriptor->writeBytes(0, buf, size);
            args->structureOutputDescriptor->complete();
        }
    } else if (args->structureOutput && args->structureOutputSize >= size) {
        bcopy(buf, args->structureOutput, size);
        args->structureOutputSize = size;
    }
    IOFree(buf, size);
    return r;
}

// ---------------------------------------------------------------------------------------------------------------
// Controls

// Pointer-free controls passed through as they are. Every other control is answered NV_ERR_NOT_SUPPORTED, which the
// userland driver treats as "feature absent".
static bool passThroughControl(NvU32 cmd)
{
    switch (cmd) {
    case NV0080_CTRL_CMD_FIFO_GET_ENGINE_CONTEXT_PROPERTIES:
    case NV2080_CTRL_CMD_GPU_GET_ENGINE_PARTNERLIST:
    case NV2080_CTRL_CMD_GPU_GET_NAME_STRING:
    case NV2080_CTRL_CMD_GPU_GET_SHORT_NAME_STRING:
    case NV2080_CTRL_CMD_GR_CTXSW_PREEMPTION_BIND:
    case NV2080_CTRL_CMD_GR_CTXSW_ZCULL_BIND:
    case NV2080_CTRL_CMD_GR_SET_CTXSW_PREEMPTION_MODE:
    case NV2080_CTRL_CMD_MC_GET_ARCH_INFO:
    case NV2080_CTRL_CMD_PERF_BOOST:
    case NV2080_CTRL_CMD_PERF_GET_CURRENT_PSTATE:
    case NV2080_CTRL_CMD_TIMER_GET_TIME:
    case NV906F_CTRL_CMD_GET_MMU_FAULT_INFO:
    case NVA06F_CTRL_CMD_BIND:
    case NVA06F_CTRL_CMD_GPFIFO_SCHEDULE:
        return true;
    }
    return false;
}

// Largest parameter block a pass-through control may carry (the V2 list controls are the biggest, ~1 KB).
enum { kMaxCtrlParams = 4096 };

NV_STATUS NVRMLegacyClient::control(NVOS54_PARAMETERS *p, void *kparams)
{
    switch (p->cmd) {
    // The V2 list controls carry their lists inline; this RM only has the V1 forms, whose lists are pointers.
    // Rebuilt here with kernel buffers.
    case NV0080_CTRL_CMD_GPU_GET_CLASSLIST_V2: {
        if (p->paramsSize != sizeof(NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS)) return NV_ERR_INVALID_PARAM_STRUCT;
        auto *v2 = (NV0080_CTRL_GPU_GET_CLASSLIST_V2_PARAMS *)kparams;
        NV0080_CTRL_GPU_GET_CLASSLIST_PARAMS v1 = {};
        v1.numClasses = NV0080_CTRL_GPU_CLASSLIST_MAX_SIZE;
        v1.classList = NV_PTR_TO_NvP64(v2->classList);
        NV_STATUS st = NvRmControl(p->hClient, p->hObject, NV0080_CTRL_CMD_GPU_GET_CLASSLIST, &v1, sizeof v1);
        v2->numClasses = st == NV_OK ? NV_MIN(v1.numClasses, (NvU32)NV0080_CTRL_GPU_CLASSLIST_MAX_SIZE) : 0;
        return st;
    }
    case NV0080_CTRL_CMD_GR_GET_INFO_V2: {
        if (p->paramsSize != sizeof(NV0080_CTRL_GR_GET_INFO_V2_PARAMS)) return NV_ERR_INVALID_PARAM_STRUCT;
        auto *v2 = (NV0080_CTRL_GR_GET_INFO_V2_PARAMS *)kparams;
        NV0080_CTRL_GR_GET_INFO_PARAMS v1 = {};
        v1.grInfoListSize = NV_MIN(v2->grInfoListSize, (NvU32)NV0080_CTRL_GR_INFO_MAX_SIZE);
        v1.grInfoList = NV_PTR_TO_NvP64(v2->grInfoList);
        return NvRmControl(p->hClient, p->hObject, NV0080_CTRL_CMD_GR_GET_INFO, &v1, sizeof v1);
    }
    case NV2080_CTRL_CMD_FB_GET_INFO_V2: {
        if (p->paramsSize != sizeof(NV2080_CTRL_FB_GET_INFO_V2_PARAMS)) return NV_ERR_INVALID_PARAM_STRUCT;
        auto *v2 = (NV2080_CTRL_FB_GET_INFO_V2_PARAMS *)kparams;
        NV2080_CTRL_FB_GET_INFO_PARAMS v1 = {};
        v1.fbInfoListSize = NV_MIN(v2->fbInfoListSize, (NvU32)NV2080_CTRL_FB_INFO_MAX_LIST_SIZE);
        v1.fbInfoList = NV_PTR_TO_NvP64(v2->fbInfoList);
        return NvRmControl(p->hClient, p->hObject, NV2080_CTRL_CMD_FB_GET_INFO, &v1, sizeof v1);
    }
    case NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2: {
        if (p->paramsSize != sizeof(NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS)) return NV_ERR_INVALID_PARAM_STRUCT;
        auto *v2 = (NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS *)kparams;
        NV0000_CTRL_GPU_GET_ID_INFO_PARAMS v1 = {};
        v1.gpuId = v2->gpuId;
        v1.szName = NvP64_NULL;
        NV_STATUS st = NvRmControl(p->hClient, p->hObject, NV0000_CTRL_CMD_GPU_GET_ID_INFO, &v1, sizeof v1);
        if (st == NV_OK) {
            v2->gpuFlags = v1.gpuFlags; v2->deviceInstance = v1.deviceInstance;
            v2->subDeviceInstance = v1.subDeviceInstance; v2->sliStatus = v1.sliStatus;
            v2->boardId = v1.boardId; v2->gpuInstance = v1.gpuInstance; v2->numaId = v1.numaId;
        }
        return st;
    }
    }
    if (!passThroughControl(p->cmd)) return NV_ERR_NOT_SUPPORTED;
    // The newer block has a routing part after the four words this RM knows.
    if (p->cmd == NV2080_CTRL_CMD_GR_SET_CTXSW_PREEMPTION_MODE && p->paramsSize >= 16)
        return NvRmControl(p->hClient, p->hObject, p->cmd, kparams, 16);
    // The 387 RM's block is one byte (NvBool bEnable), as NVIDIA's own driver passes it.
    const NvU32 size = p->cmd == NVA06F_CTRL_CMD_GPFIFO_SCHEDULE ? 1 : p->paramsSize;
    return NvRmControl(p->hClient, p->hObject, p->cmd, kparams, size);
}

// ---------------------------------------------------------------------------------------------------------------
// Object allocation

// Classes a connection may allocate, with the largest parameter block it may pass (sizes from the 610 headers; this
// RM reads the leading fields, which keep their order across versions - checked for the channel block against
// NVIDIA's own GeForceWeb.kext). 0 = no parameters.
static int allocParamsSize(NvU32 cls)
{
    switch (cls) {
    case 0x0080: return 56;    // NV01_DEVICE_0
    case 0x2080: return 4;     // NV20_SUBDEVICE_0
    case 0x90f1: return 56;    // FERMI_VASPACE_A
    case 0x0002: return 32;    // NV01_CONTEXT_DMA
    case 0xa06c: return 20;    // KEPLER_CHANNEL_GROUP_A
    case 0xa06f: case 0xa16f: case 0xb06f: case 0xc06f: return 376;   // Kepler / Maxwell / Pascal GPFIFO channels
    case 0x0040: case 0x003e: case 0x50a0: return 128;  // local / system / virtual memory (NV_MEMORY_ALLOCATION_PARAMS)
    case 0xa0b5: case 0xb0b5: case 0xc0b5: case 0xc1b5: return 8;     // copy engines
    // engine objects with no parameters: 2D, M2MF, 3D and compute for Kepler..Pascal
    case 0x902d: case 0xa040: case 0xa140:
    case 0xa097: case 0xa197: case 0xb097: case 0xb197: case 0xc097: case 0xc197:
    case 0xa0c0: case 0xa1c0: case 0xb0c0: case 0xb1c0: case 0xc0c0: case 0xc1c0:
        return 0;
    }
    return -1;
}

NV_STATUS NVRMLegacyClient::alloc(NVOS21_PARAMETERS *p)
{
    if (p->hClass == NV01_ROOT_CLIENT || p->hClass == NV01_ROOT || p->hClass == NV01_ROOT_NON_PRIV) {
        NvU32 h = 0;
        NV_STATUS st = NvRmAllocRoot(&h);
        if (st != NV_OK) return st;
        if (!addClient(h)) { NvRmFree(h, h, h); return NV_ERR_INSUFFICIENT_RESOURCES; }
        p->hObjectNew = h;
        return NV_OK;
    }
    if (!ownsClient(p->hRoot)) return NV_ERR_INVALID_CLIENT;
    int sz = allocParamsSize(p->hClass);
    if (sz < 0) return NV_ERR_NOT_SUPPORTED;
    // A channel of this kernel-API client may be privileged in the RM (nvrml_policy.h): accounts other than root and
    // the window server are refused unless nvrmlchan is set. A channel always needs its parameter block.
    const bool channel = nvrml_is_channel_class(p->hClass);
    if (channel) {
        uint32_t probe = 0;
        if (!nvrml_channel_admit(fUid, gChanValve, &probe)) {
            LOG("channel refused for pid %d uid %u (boot-arg nvrmlchan not set)", fPid, fUid);
            return NV_ERR_INSUFFICIENT_PERMISSIONS;
        }
        if (NvP64_VALUE(p->pAllocParms) == NULL) return NV_ERR_INVALID_ARGUMENT;
    }
    // Room is checked before the RM call and the record is written only after it succeeds, so a failed or
    // duplicate allocation never touches the table.
    if (!hasRoom()) return NV_ERR_INSUFFICIENT_RESOURCES;
    if (sz == 0 || NvP64_VALUE(p->pAllocParms) == NULL) {
        NV_STATUS st0 = NvRmAlloc(p->hRoot, p->hObjectParent, p->hObjectNew, p->hClass, NULL);
        if (st0 == NV_OK) recordObj(p->hRoot, p->hObjectNew, p->hObjectParent, p->hClass);
        return st0;
    }
    void *k = bridgeAlloc(sz);
    if (!k) return NV_ERR_NO_MEMORY;
    if (copyin((user_addr_t)NvP64_VALUE(p->pAllocParms), k, sz)) { IOFree(k, sz); return NV_ERR_INVALID_ARGUMENT; }
    // Fields that are addresses or kernel-only in these blocks are cleared, so nothing user-chosen is used as one.
    if (sz == 376) {   // channel: the memory descriptors after the handles are physical placements for kernel use
        NV_CHANNEL_ALLOC_PARAMS *c = (NV_CHANNEL_ALLOC_PARAMS *)k;
        bzero(&c->instanceMem, sizeof c->instanceMem); bzero(&c->userdMem, sizeof c->userdMem);
        bzero(&c->ramfcMem, sizeof c->ramfcMem); bzero(&c->mthdbufMem, sizeof c->mthdbufMem);
        bzero(&c->errorNotifierMem, sizeof c->errorNotifierMem);
        bzero(&c->eccErrorNotifierMem, sizeof c->eccErrorNotifierMem);
        c->internalFlags = 0;
        NvU32 fl = c->flags;
        if (!nvrml_channel_admit(fUid, gChanValve, &fl)) { IOFree(k, sz); return NV_ERR_INSUFFICIENT_PERMISSIONS; }
        c->flags = fl;
    } else if (sz == 128) {
        NV_MEMORY_ALLOCATION_PARAMS *m = (NV_MEMORY_ALLOCATION_PARAMS *)k;
        m->address = NvP64_NULL;
    }
    NV_STATUS st = NvRmAlloc(p->hRoot, p->hObjectParent, p->hObjectNew, p->hClass, k);
    if (st == NV_OK) { recordObj(p->hRoot, p->hObjectNew, p->hObjectParent, p->hClass); copyout(k, (user_addr_t)NvP64_VALUE(p->pAllocParms), sz); }
    IOFree(k, sz);
    return st;
}

// NVOS02: only host-memory import (OS descriptor) is offered. The user range is wired and mapped into the kernel,
// and that kernel mapping is what the RM is given.
NV_STATUS NVRMLegacyClient::allocMemory(nv_ioctl_nvos02_parameters_with_fd *w)
{
    NVOS02_PARAMETERS *p = &w->params;
    if (!ownsClient(p->hRoot)) return NV_ERR_INVALID_CLIENT;
    // The RM's older way to make memory: 0x70 = a GPU address space, 0x3e = system memory, 0x40 = video memory. No
    // address comes from the caller, and the kernel address the RM returns is not handed back.
    if (p->hClass == 0x0070 || p->hClass == 0x003e || p->hClass == 0x0040) {
        if (p->hClass != 0x0070 && p->limit >= (256ULL << 20)) return NV_ERR_INVALID_ARGUMENT;
        if (!hasRoom()) return NV_ERR_INSUFFICIENT_RESOURCES;
        void *addr = nullptr; NvU64 lim = p->limit;
        NV_STATUS s0 = NvRmAllocMemory64(p->hRoot, p->hObjectParent, p->hObjectNew, p->hClass, p->flags, &addr, &lim);
        p->pMemory = NvP64_NULL;
        if (s0 == NV_OK) { p->limit = lim; recordObj(p->hRoot, p->hObjectNew, p->hObjectParent, p->hClass); }
        return s0;
    }
    if (p->hClass != NV01_MEMORY_SYSTEM_OS_DESCRIPTOR) return NV_ERR_NOT_SUPPORTED;
    user_addr_t ua = (user_addr_t)NvP64_VALUE(p->pMemory);
    NvU64 len = p->limit + 1;
    if (!ua || !len || len > (1ULL << 32) || (ua & PAGE_MASK)) return NV_ERR_INVALID_ARGUMENT;
    HostMem *slot = nullptr;
    unsigned usedHost = 0;
    for (HostMem &h : fOwner->fHost) { if (h.md) usedHost++; else if (!slot) slot = &h; }
    if (!fSystem && userShareFull(usedHost, kMaxHostMem)) return NV_ERR_INSUFFICIENT_RESOURCES;
    if (!slot || !hasRoom()) return NV_ERR_INSUFFICIENT_RESOURCES;
    IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRange(ua, len, kIODirectionInOut, fTask);
    if (!md) return NV_ERR_NO_MEMORY;
    if (md->prepare() != kIOReturnSuccess) { md->release(); return NV_ERR_INVALID_ADDRESS; }
    IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere);
    if (!map) { md->complete(); md->release(); return NV_ERR_NO_MEMORY; }
    void *kva = (void *)map->getVirtualAddress();
    NvU64 limit = p->limit;
    NV_STATUS st = NvRmAllocMemory64(p->hRoot, p->hObjectParent, p->hObjectNew, p->hClass, p->flags, &kva, &limit);
    if (st != NV_OK) { map->release(); md->complete(); md->release(); return st; }
    *slot = HostMem{ p->hRoot, p->hObjectNew, md, map };
    recordObj(p->hRoot, p->hObjectNew, p->hObjectParent, p->hClass);
    return NV_OK;
}

// ---------------------------------------------------------------------------------------------------------------
// CPU mappings

static NvU32 cachingOf(NvU32 flags)
{
    switch (DRF_VAL(OS33, _FLAGS, _CACHING_TYPE, flags)) {
    case NVOS33_FLAGS_CACHING_TYPE_UNCACHED: return kIOMapInhibitCache;
    case NVOS33_FLAGS_CACHING_TYPE_WRITECOMBINED: return kIOMapWriteCombineCache;
    default: return kIOMapDefaultCache;
    }
}

// NvRmMapMemory maps the object into the kernel; its physical pages are mapped again into the caller's task here.
// The user receives that task address; the mapping is owned by its MapRec and torn down in releaseMaps.
NV_STATUS NVRMLegacyClient::mapMemory(nv_ioctl_nvos33_parameters_with_fd *w)
{
    NVOS33_PARAMETERS *p = &w->params;
    if (!ownsClient(p->hClient)) return NV_ERR_INVALID_CLIENT;
    if (!p->length || p->length > (1ULL << 32)) return NV_ERR_INVALID_ARGUMENT;
    if (fOwner->fMapCount >= kMaxMaps || (!fSystem && userShareFull(fOwner->fMapCount, kMaxMaps))) return NV_ERR_INSUFFICIENT_RESOURCES;
    MapRec *slot = (MapRec *)bridgeAlloc(sizeof *slot);
    if (!slot) return NV_ERR_NO_MEMORY;
    void *kva = nullptr;
    NV_STATUS st = NvRmMapMemory(p->hClient, p->hDevice, p->hMemory, p->offset, p->length, &kva, p->flags);
    if (st != NV_OK) { IOFree(slot, sizeof *slot); return st; }
    UInt32 n = 0;
    const uintptr_t base = (uintptr_t)kva & ~(uintptr_t)PAGE_MASK;
    const NvU64 off = (uintptr_t)kva & PAGE_MASK, len = round_page(p->length + off);
    const vm_size_t rsize = (vm_size_t)(len >> PAGE_SHIFT) * sizeof(IOAddressRange);
    IOAddressRange *r = (IOAddressRange *)IOMalloc(rsize);
    for (NvU64 o = 0; r && o < len; o += PAGE_SIZE) {
        ppnum_t pn = pmap_find_phys(kernel_pmap, (addr64_t)(base + o));
        if (!pn) { n = 0; break; }
        NvU64 pa = ptoa_64(pn);
        if (n && r[n - 1].address + r[n - 1].length == pa) r[n - 1].length += PAGE_SIZE;
        else r[n++] = IOAddressRange{ pa, PAGE_SIZE };
    }
    IOMemoryDescriptor *md = n ? IOMemoryDescriptor::withAddressRanges(r, n, kIODirectionInOut | kIOMemoryMapperNone, nullptr)
                               : nullptr;
    if (r) IOFree(r, rsize);   // the descriptor keeps its own copy
    IOMemoryMap *umap = md ? md->createMappingInTask(fTask, 0, kIOMapAnywhere | cachingOf(p->flags)) : nullptr;
    if (!umap) {
        if (md) md->release();
        NvRmUnmapMemory(p->hClient, p->hDevice, p->hMemory, kva, 0);
        IOFree(slot, sizeof *slot);
        return n ? NV_ERR_NO_MEMORY : NV_ERR_INVALID_ADDRESS;
    }
    const NvU64 uva = umap->getVirtualAddress() + off;
    MapRec **head = &fOwner->fMaps[bucketOf(p->hMemory)];
    *slot = MapRec{ *head, uva, p->hClient, p->hDevice, p->hMemory, kva, p->length, md, umap };
    *head = slot; fOwner->fMapCount++;
    p->pLinearAddress = (NvP64)uva;
    return NV_OK;
}

NV_STATUS NVRMLegacyClient::unmapMemory(NVOS34_PARAMETERS *p)
{
    if (!ownsClient(p->hClient)) return NV_ERR_INVALID_CLIENT;
    for (MapRec *m = fOwner->fMaps[bucketOf(p->hMemory)]; m; m = m->next)
        if (m->cookie == (NvU64)p->pLinearAddress && m->hClient == p->hClient) return endMap(m, p->flags);
    return NV_ERR_INVALID_ARGUMENT;
}

// Mappings are made in mapMemory; nothing is handed out through IOConnectMapMemory.
IOReturn NVRMLegacyClient::clientMemoryForType(UInt32, IOOptionBits *, IOMemoryDescriptor **) { return kIOReturnUnsupported; }

// ---------------------------------------------------------------------------------------------------------------
// Escape dispatch

// The window server's Vulkan driver asks for the picture memory of a screen, to copy a finished frame into it on the card
// (nvweb_screen.h). NVAccel knows which memory that is; the RM client gets a duplicate of the handle, for itself only.
IOReturn NVRMLegacyClient::screen(NVWebScreen *q)
{
    if (!fScreenOk) {
        char name[32] = ""; proc_name(fPid, name, sizeof name);
        if (!fSystem || strncmp(name, "WindowServer", sizeof name)) return kIOReturnNotPermitted;
        fScreenOk = true;
    }
    static IOService *accel;                   // kept: the accelerator stays for as long as the Mac runs
    static const OSSymbol *fn;
    IOService *a = __atomic_load_n(&accel, __ATOMIC_ACQUIRE);
    if (!a) {
        if (OSDictionary *m = IOService::serviceMatching("NVAccel")) { a = IOService::copyMatchingService(m); m->release(); }
        if (!a) return kIOReturnNotReady;
        const OSSymbol *s = OSSymbol::withCString(NVWEB_FN_SCREEN);
        if (!OSCompareAndSwapPtr(nullptr, (void *)s, (void *volatile *)&fn) && s) s->release();
        if (!OSCompareAndSwapPtr(nullptr, a, (void *volatile *)&accel)) { a->release(); a = accel; }
    }
    const NvU32 c = q->hClient, d = q->hDevice, m = q->hMemory;
    IOReturn r = a->callPlatformFunction(fn, false, q, nullptr, nullptr, nullptr);
    if (r != kIOReturnSuccess || q->op != kScreenOpen) return r;
    const NvU32 fromClient = q->hClient, from = q->hMemory;
    q->hClient = c; q->hDevice = d; q->hMemory = 0;
    if (q->status != kScreenYes) return r;
    IOLockLock(fOwner->fLock);
    NvU32 st = NV_ERR_INVALID_CLIENT;
    if (ownsClient(c) && m && hasRoom()) st = NvRmDupObject(c, d, m, fromClient, from, 0);
    if (st == NV_OK) { recordObj(c, m, d, 0x0040); q->hMemory = m; }
    else { q->status = kScreenRefused; q->trust = (int32_t)st; }
    IOLockUnlock(fOwner->fLock);
    static SInt32 said;
    if (OSAddAtomic(1, &said) < 12) LOG("screen: output %u's picture memory 0x%x/0x%x (%llu bytes) for the window server as 0x%x: 0x%x", q->head, fromClient, from, q->size, m, st);
    return r;
}

IOReturn NVRMLegacyClient::esc(uint32_t cmd, void *data, uint32_t size)
{
    if (cmd == NVWEB_ESC_SCREEN) return size == sizeof(NVWebScreen) ? screen((NVWebScreen *)data) : kIOReturnBadArgument;
    IOLockLock(fOwner->fLock);
    IOReturn r = kIOReturnSuccess;
    switch (cmd) {
    case NV_ESC_CHECK_VERSION_STR: {
        // The userland driver was built against a newer RM; this bridge is the compatibility layer, so it agrees.
        if (size < sizeof(nv_ioctl_rm_api_version_t)) { r = kIOReturnBadArgument; break; }
        ((nv_ioctl_rm_api_version_t *)data)->reply = NV_RM_API_VERSION_REPLY_RECOGNIZED;
        break;
    }
    case NV_ESC_CARD_INFO: {
        if (size < sizeof(nv_ioctl_card_info_t)) { r = kIOReturnBadArgument; break; }
        bzero(data, size);
        nv_ioctl_card_info_t *ci = (nv_ioctl_card_info_t *)data;
        IOPCIDevice *d = fOwner->fPci;
        ci->valid = NV_TRUE;
        ci->pci_info.domain = 0; ci->pci_info.bus = d->getBusNumber();
        ci->pci_info.slot = d->getDeviceNumber(); ci->pci_info.function = d->getFunctionNumber();
        ci->pci_info.vendor_id = d->configRead16(kIOPCIConfigVendorID);
        ci->pci_info.device_id = d->configRead16(kIOPCIConfigDeviceID);
        ci->gpu_id = (NvU32)((ci->pci_info.bus << 8) | (ci->pci_info.slot << 3) | ci->pci_info.function);
        break;
    }
    case NV_ESC_REGISTER_FD:
        break;
    case NV_ESC_ALLOC_OS_EVENT:
    case NV_ESC_FREE_OS_EVENT:
        r = kIOReturnUnsupported;
        break;
    case NV_ESC_RM_ALLOC: {
        if (size != sizeof(NVOS21_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS21_PARAMETERS *p = (NVOS21_PARAMETERS *)data;
        p->status = alloc(p);
        break;
    }
    case NV_ESC_RM_ALLOC_MEMORY: {
        if (size != sizeof(nv_ioctl_nvos02_parameters_with_fd)) { r = kIOReturnBadArgument; break; }
        auto *p = (nv_ioctl_nvos02_parameters_with_fd *)data;
        p->params.status = allocMemory(p);
        break;
    }
    case NV_ESC_RM_ALLOC_CONTEXT_DMA2: {
        if (size != sizeof(NVOS39_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS39_PARAMETERS *p = (NVOS39_PARAMETERS *)data;   // hObjectParent names the RM client here
        if (!ownsClient(p->hObjectParent)) { p->status = NV_ERR_INVALID_CLIENT; break; }
        if (p->hClass != 0x0002) { p->status = NV_ERR_NOT_SUPPORTED; break; }
        if (!hasRoom()) { p->status = NV_ERR_INSUFFICIENT_RESOURCES; break; }
        p->status = NvRmAllocContextDma2(p->hObjectParent, p->hObjectNew, p->hClass, p->flags, p->hMemory, p->offset, p->limit);
        if (p->status == NV_OK) recordObj(p->hObjectParent, p->hObjectNew, 0, p->hClass);
        break;
    }
    case NV_ESC_RM_FREE: {
        if (size != sizeof(NVOS00_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS00_PARAMETERS *p = (NVOS00_PARAMETERS *)data;
        if (!ownsClient(p->hRoot)) { p->status = NV_ERR_INVALID_CLIENT; break; }
        // Every user mapping and host import that the free can destroy goes first. Memory objects live under a
        // device or subdevice, so freeing the client or one of those tears down all of the client's mappings;
        // freeing anything else tears down the mappings of that object only. Done before the free, and kept done
        // if the free then fails: losing a mapping is safe, a mapping that outlives its pages is not.
        const bool wide = p->hObjectOld == p->hRoot || !isLeaf(p->hRoot, p->hObjectOld);
        releaseMaps(p->hRoot, wide ? 0 : p->hObjectOld);
        releaseHostMem(p->hRoot, wide ? 0 : p->hObjectOld);
        p->status = NvRmFree(p->hRoot, p->hObjectParent, p->hObjectOld);
        if (p->status == NV_OK) {
            if (p->hObjectOld == p->hRoot) { dropObjs(p->hRoot, 0); dropClient(p->hRoot); }
            else dropObjs(p->hRoot, p->hObjectOld);
        }
        break;
    }
    case NV_ESC_RM_CONTROL: {
        if (size != sizeof(NVOS54_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS54_PARAMETERS *p = (NVOS54_PARAMETERS *)data;
        if (!ownsClient(p->hClient)) { p->status = NV_ERR_INVALID_CLIENT; break; }
        if (!p->paramsSize || p->paramsSize > kMaxCtrlParams || !NvP64_VALUE(p->params)) {
            p->status = NV_ERR_INVALID_ARGUMENT; break; }
        // Always a full, zeroed kMaxCtrlParams buffer: the RM writes its own struct size, which is never larger, so a
        // short paramsSize from the caller cannot make it write past the allocation.
        void *k = bridgeAlloc(kMaxCtrlParams);
        if (!k) { p->status = NV_ERR_NO_MEMORY; break; }
        user_addr_t up = (user_addr_t)NvP64_VALUE(p->params);
        if (copyin(up, k, p->paramsSize)) { IOFree(k, kMaxCtrlParams); p->status = NV_ERR_INVALID_ARGUMENT; break; }
        p->status = control(p, k);
        copyout(k, up, p->paramsSize);
        IOFree(k, kMaxCtrlParams);
        break;
    }
    case NV_ESC_RM_MAP_MEMORY: {
        if (size != sizeof(nv_ioctl_nvos33_parameters_with_fd)) { r = kIOReturnBadArgument; break; }
        auto *p = (nv_ioctl_nvos33_parameters_with_fd *)data;
        p->params.status = mapMemory(p);
        break;
    }
    case NV_ESC_RM_UNMAP_MEMORY: {
        if (size != sizeof(NVOS34_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS34_PARAMETERS *p = (NVOS34_PARAMETERS *)data;
        p->status = unmapMemory(p);
        break;
    }
    case NV_ESC_RM_MAP_MEMORY_DMA: {
        if (size != sizeof(NVOS46_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS46_PARAMETERS *p = (NVOS46_PARAMETERS *)data;
        if (!ownsClient(p->hClient)) { p->status = NV_ERR_INVALID_CLIENT; break; }
        NvU64 dmaOffset = p->dmaOffset;
        p->status = NvRmMapMemoryDma(p->hClient, p->hDevice, p->hDma, p->hMemory, p->offset, p->length, p->flags,
                                     &dmaOffset);
        p->dmaOffset = dmaOffset;
        break;
    }
    case NV_ESC_RM_UNMAP_MEMORY_DMA: {
        if (size != sizeof(NVOS47_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS47_PARAMETERS *p = (NVOS47_PARAMETERS *)data;
        if (!ownsClient(p->hClient)) { p->status = NV_ERR_INVALID_CLIENT; break; }
        p->status = NvRmUnmapMemoryDma(p->hClient, p->hDevice, p->hDma, p->hMemory, p->flags, p->dmaOffset);
        break;
    }
    case NV_ESC_RM_DUP_OBJECT: {
        if (size != sizeof(NVOS55_PARAMETERS)) { r = kIOReturnBadArgument; break; }
        NVOS55_PARAMETERS *p = (NVOS55_PARAMETERS *)data;
        if (!ownsClient(p->hClient) || !ownsClient(p->hClientSrc)) { p->status = NV_ERR_INVALID_CLIENT; break; }
        if (!hasRoom()) { p->status = NV_ERR_INSUFFICIENT_RESOURCES; break; }
        p->status = NvRmDupObject(p->hClient, p->hParent, p->hObject, p->hClientSrc, p->hObjectSrc, p->flags);
        // A duplicate carries its source's class; an unknown source is recorded as a device so its free stays wide.
        if (p->status == NV_OK) {
            NvU32 cls = 0x0080;
            if (const Obj *o = findObj(p->hClientSrc, p->hObjectSrc)) cls = o->cls;
            recordObj(p->hClient, p->hObject, p->hParent, cls);
        }
        break;
    }
    default:
        r = kIOReturnUnsupported;
    }
    IOLockUnlock(fOwner->fLock);
    return r;
}
