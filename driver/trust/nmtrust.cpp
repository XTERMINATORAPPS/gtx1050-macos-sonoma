/*
 * NullMoth driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: GPL-3.0-only
 * Changed 2026-12 for macOS 14: runs on Sonoma only, and trusts the listed files in /Library/GPUBundles only.
 * Also lets Apple's audio driver accept the sound part of a GTX 1050 (see onAudio).
 */

// NMTrust: lets macOS keep code signing (AMFI) switched on while the driver's own files load.
//
// WindowServer is an Apple platform process, and AMFI's library validation lets a platform process map only Apple's
// code ("mapping process is a platform binary, but mapped file is not"). The driver's Metal plugin is not Apple's, so
// until now the setup switched AMFI off for the whole machine (amfi_get_out_of_my_way=0x1). That also switched off
// entitlement checks and library validation for every other program.
//
// This plugin narrows that to an allow-list: the kernel's two library-validation entry points
// (mac_file_check_library_validation and mac_file_check_mmap) are wrapped, and a file is let through without asking
// AMFI only when the code directory hash (cdhash) of its signature is one the installer listed (NMTrustList.kext,
// NMTrustCDHashes, 20-byte entries) AND the file is in the driver's own folder (/Library/GPUBundles). Every other file goes to AMFI unchanged. With an empty or missing list, or when
// any check below cannot be made, the wrapper behaves exactly like stock macOS.
//
// For a listed file the whole check is answered here, so the other MAC policies behind the same two entry points (the
// Sandbox among them) are not asked about that mapping either: the kernel offers no way to ask all of them but one.
// The list holds the driver's own files, which every Metal app loads.
//
// The cdhash is read from the signature the kernel already validated for that file (csfg_get_cdhash), so a changed
// file has a different cdhash and is not trusted. The list lives inside the auxiliary kernel collection: changing it
// needs root and a collection rebuild.

// Lilu's headers carry their own sign-conversion and shadow warnings; ours are still checked below them
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wsign-conversion"
#pragma clang diagnostic ignored "-Wshadow"
#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#pragma clang diagnostic pop
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <libkern/OSAtomic.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#ifndef CTLFLAG_KERN
#define CTLFLAG_KERN 0x01000000     // another kext (NVAccel, at startup) may read these too
#endif

static constexpr size_t kHashLen = 20;            // CS_CDHASH_LEN
static constexpr size_t kMaxHashes = 256;
static uint8_t gHashes[kMaxHashes][kHashLen];
static volatile SInt32 gHashCount = 0;            // set once, after gHashes is filled
static volatile SInt32 gLoadState = 0;            // 0 not tried, 1 loading, 2 done

// The kernel's own walk from an open file to the cdhash of its validated signature (fileglob -> vnode -> signature blob
// at that offset; it answers NULL for anything that is not a vnode-backed file). Using it keeps this kext free of
// structure offsets, so a kernel whose layout differs cannot be misread.
using csfg_get_cdhash_t = uint8_t *(*)(void *fg, uint64_t offset, size_t *cdhashSize);
static csfg_get_cdhash_t gCdhashOf;
// ... and to the file's path (vn_getpath of the same vnode).
using csfg_get_path_t = int (*)(void *fg, char *path, int *len);
static csfg_get_path_t gPathOf;

static mach_vm_address_t orgCheckLV, orgCheckMmap;

static SInt64 gAllowed = 0, gPassed = 0, gElsewhere = 0;
static int gRouted = 0;
SYSCTL_INT (_debug, OID_AUTO, nmtrust_routed, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gRouted, 0, "library-validation wrappers in place (2 = both)");
SYSCTL_INT (_debug, OID_AUTO, nmtrust_hashes, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, (int *)&gHashCount, 0, "cdhashes on the allow-list");
SYSCTL_QUAD(_debug, OID_AUTO, nmtrust_allowed, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gAllowed, "mappings let through because the file is on the list");
SYSCTL_QUAD(_debug, OID_AUTO, nmtrust_elsewhere, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gElsewhere, "listed files met outside the driver's folders (left to AMFI)");
SYSCTL_QUAD(_debug, OID_AUTO, nmtrust_passed, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gPassed, "checks handed to AMFI unchanged");

// The list is published by NMTrustList.kext, a codeless kext the driver installer writes (one 20-byte cdhash per
// installed driver file) and builds into the auxiliary kernel collection with the driver, so a driver update changes the
// list without touching OpenCore. This kext's own personality may carry entries too (a test build). The registry is
// asked at most once a second until the list service exists; until then every check goes to AMFI.
static uint64_t gNextLook = 0;
// The list kext is part of the collection loaded at startup, so it is in the registry within the first moments of a boot
// or not until the next one. The lookup runs from the checks themselves (at most once a second); after this many empty
// looks it stops, so a Mac without the list (driver removed, list kext left out) does not walk the registry for good.
static const SInt32 kMaxLooks = 300;
static SInt32 gLooks = 0;
static const OSSymbol *gListKey = nullptr;

static SInt32 addHashes(OSObject *prop, SInt32 n) {
    auto arr = OSDynamicCast(OSArray, prop);
    for (unsigned i = 0; arr && i < arr->getCount() && n < (SInt32)kMaxHashes; i++) {
        auto d = OSDynamicCast(OSData, arr->getObject(i));
        if (!d || d->getLength() != kHashLen) continue;          // a malformed entry is skipped, never partly used
        memcpy(gHashes[n], d->getBytesNoCopy(), kHashLen);
        n++;
    }
    return n;
}

static void loadList() {
    if (gLoadState == 2) return;
    uint64_t now = mach_absolute_time();
    if (now < gNextLook) return;
    if (!OSCompareAndSwap(0, 1, &gLoadState)) return;
    uint64_t second; nanoseconds_to_absolutetime(1000000000ULL, &second);
    gNextLook = now + second;
    // this kext's own entries first, then the installer's list once it is published; entries already in place are
    // written again with the same bytes at the same positions, so a check running meanwhile never sees a torn entry
    SInt32 n = ADDPR(selfInstance) ? addHashes(ADDPR(selfInstance)->getProperty("NMTrustCDHashes"), 0) : 0;
    // A codeless kext's service is attached under IOResources but never registered (measured: "!registered,
    // !matched"), so a matching lookup does not see it: walk IOResources' children for the one carrying the marker.
    IORegistryEntry *list = nullptr;
    if (!gListKey) gListKey = OSSymbol::withCStringNoCopy("NMTrustList");   // made once (only this thread writes it)
    IOService *res = IOService::getResourceService();
    OSIterator *it = (res && gListKey) ? res->getChildIterator(gIOServicePlane) : nullptr;
    if (it) {
        while (auto e = OSDynamicCast(IORegistryEntry, it->getNextObject())) {
            // exactly an IOService (what a codeless kext's personality creates): a driver class of its own could take
            // properties from user space, the base class takes none
            if (e->getMetaClass() != IOService::metaClass || e->getProperty(gListKey) != kOSBooleanTrue) continue;
            // and it comes from the installer's list kext, not from another kext's personality carrying the same marker.
            // A codeless personality names the kext that holds its class (com.apple.kpi.iokit) as its bundle, so the
            // kernel records the kext that published it under IOPersonalityPublisher; only a personality whose bundle
            // name is the publishing kext's own has no publisher entry.
            auto owner = OSDynamicCast(OSString, e->getProperty("IOPersonalityPublisher"));
            if (!owner && !e->getProperty("IOPersonalityPublisher")) owner = OSDynamicCast(OSString, e->getProperty("CFBundleIdentifier"));
            if (owner && owner->isEqualTo("com.nullmoth.NMTrustList")) { list = e; list->retain(); break; }
        }
        it->release();
    }
    if (list) { n = addHashes(list->getProperty("NMTrustCDHashes"), n); list->release(); }
    OSSynchronizeIO();
    if (n > gHashCount) gHashCount = n;
    if (list) SYSLOG("nmtrust", "%d cdhash(es) on the allow-list", (int)n);
    if (!list && ++gLooks >= kMaxLooks) {
        SYSLOG("nmtrust", "no allow-list kext in the registry; not looking again until the next start");
        gLoadState = 2;
        return;
    }
    gLoadState = list ? 2 : 0;                                   // no list yet: look again in a second
}

// A listed file is trusted where the installer put it, not wherever a copy of it turns up: the driver's own folder, which
// takes root to write. (NullMoth's version also accepts a copy on the Preboot volume; none is made here.)
static bool inDriverFolder(const char *path) {
    static const char kBundles[] = "/Library/GPUBundles/";
    return strncmp(path, kBundles, sizeof(kBundles) - 1) == 0;
}

static bool trusted(void *fg, off_t offset) {
    if (gLoadState != 2) loadList();
    const SInt32 n = gHashCount;
    if (n <= 0 || !fg || !gCdhashOf || !gPathOf) return false;
    size_t len = 0;
    const uint8_t *h = gCdhashOf(fg, (uint64_t)offset, &len);
    if (!h || len != kHashLen) return false;                                   // no validated signature: AMFI decides
    bool listed = false;
    for (SInt32 i = 0; i < n && !listed; i++) listed = memcmp(h, gHashes[i], kHashLen) == 0;
    if (!listed) return false;
    // only now, for the driver's own files, the path (a kernel allocation per check would be too much for every mapping)
    bool here = false;
    int plen = MAXPATHLEN;
    char *path = static_cast<char *>(IOMalloc(MAXPATHLEN));
    if (path) {
        if (gPathOf(fg, path, &plen) == 0) { path[MAXPATHLEN - 1] = 0; here = inDriverFolder(path); }
        IOFree(path, MAXPATHLEN);
    }
    if (!here) OSIncrementAtomic64(&gElsewhere);
    return here;
}

static int wrapCheckLV(void *p, void *fg, off_t sliceOffset, user_long_t msg, size_t msgSize) {
    if (trusted(fg, sliceOffset)) { OSIncrementAtomic64(&gAllowed); return 0; }
    OSIncrementAtomic64(&gPassed);
    return FunctionCast(wrapCheckLV, orgCheckLV)(p, fg, sliceOffset, msg, msgSize);
}

// Only executable mappings are let through here: that is the one case in which AMFI's mmap check refuses a file (for
// any other mapping it only takes the right to make it executable later out of *maxprot, which stays as AMFI sets it).
static int wrapCheckMmap(void *cred, void *fg, int prot, int flags, uint64_t filePos, int *maxprot) {
    if ((prot & 0x4 /* PROT_EXEC */) && trusted(fg, (off_t)filePos)) { OSIncrementAtomic64(&gAllowed); return 0; }
    OSIncrementAtomic64(&gPassed);
    return FunctionCast(wrapCheckMmap, orgCheckMmap)(cred, fg, prot, flags, filePos, maxprot);
}

static void onPatcherLoad(void *, KernelPatcher &patcher) {
    gCdhashOf = reinterpret_cast<csfg_get_cdhash_t>(patcher.solveSymbol(KernelPatcher::KernelID, "_csfg_get_cdhash"));
    gPathOf = reinterpret_cast<csfg_get_path_t>(patcher.solveSymbol(KernelPatcher::KernelID, "_csfg_get_path"));
    patcher.clearError();
    if (!gCdhashOf || !gPathOf) {
        // without them nothing can be matched; leave the kernel untouched (stock behaviour)
        SYSLOG("nmtrust", "csfg_get_cdhash / csfg_get_path not found (%d %d): not routing", !!gCdhashOf, !!gPathOf);
        return;
    }
    KernelPatcher::RouteRequest lv { "_mac_file_check_library_validation", wrapCheckLV, orgCheckLV };
    if (patcher.routeMultiple(KernelPatcher::KernelID, &lv, 1)) gRouted++;
    else SYSLOG("nmtrust", "could not wrap mac_file_check_library_validation (%d)", patcher.getError());
    patcher.clearError();
    KernelPatcher::RouteRequest mm { "_mac_file_check_mmap", wrapCheckMmap, orgCheckMmap };
    if (patcher.routeMultiple(KernelPatcher::KernelID, &mm, 1)) gRouted++;
    else SYSLOG("nmtrust", "could not wrap mac_file_check_mmap (%d)", patcher.getError());
    patcher.clearError();
    SYSLOG("nmtrust", "%d of 2 library-validation wrappers in place", gRouted);
}

// Sound over HDMI. AppleHDAController only starts on audio chips from its own list, which ends with the GTX 700 series. The
// last NVIDIA entry has no chip number (0000) and can never match; it gets the number of the GTX 1050's (0fb9). Its settings
// are the ones of the newest cards on the list. AppleALC does the same thing on macOS 10.13. Memory only, no file is changed.
static int gAudio = 0;
SYSCTL_INT (_debug, OID_AUTO, nmtrust_hda, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gAudio, 0, "HDMI sound of the GTX 1050: 0 driver not met yet, 1 added to its list, -1 list not found, -2 switched off, -3 Lilu refused");
static const char *kAudioPath[] { "/System/Library/Extensions/AppleHDA.kext/Contents/PlugIns/AppleHDAController.kext/Contents/MacOS/AppleHDAController" };
static KernelPatcher::KextInfo gAudioKext { "com.apple.driver.AppleHDAController", kAudioPath, 1, {}, {}, KernelPatcher::KextInfo::Unloaded };
static const uint8_t kAudioFind[]    { 0xde, 0x10, 0x00, 0x00, 1, 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0x28, 0, 0x28, 0, 0x28, 0, 0x28, 0, 1, 0, 0, 0 };
static const uint8_t kAudioReplace[] { 0xde, 0x10, 0xb9, 0x0f, 1, 0, 0, 0, 1, 0, 1, 0, 1, 0, 1, 0, 0x28, 0, 0x28, 0, 0x28, 0, 0x28, 0, 1, 0, 0, 0 };
static_assert(sizeof(kAudioFind) == sizeof(kAudioReplace), "same size");
static void onAudio(void *, KernelPatcher &patcher, size_t index, mach_vm_address_t address, size_t size) {
    if (gAudio || index != gAudioKext.loadIndex) return;
    patcher.clearError();
    KernelPatcher::LookupPatch p { &gAudioKext, kAudioFind, kAudioReplace, sizeof(kAudioFind), 1 };
    patcher.applyLookupPatch(&p);
    gAudio = patcher.getError() == KernelPatcher::Error::NoError ? 1 : -1;
    patcher.clearError();
    SYSLOG("nmtrust", "HDMI sound: %s", gAudio == 1 ? "GTX 1050 added to the audio driver's list" : "the audio driver's list was not found");
}

static void pluginStart() {
    sysctl_register_oid(&sysctl__debug_nmtrust_hda);
    if (checkKernelArgument("-nmtrustnohda")) gAudio = -2;
    else if (lilu.onKextLoad(&gAudioKext, 1, onAudio) != LiluAPI::Error::NoError) gAudio = -3;     // the rest works without it
    sysctl_register_oid(&sysctl__debug_nmtrust_routed);
    sysctl_register_oid(&sysctl__debug_nmtrust_hashes);
    sysctl_register_oid(&sysctl__debug_nmtrust_allowed);
    sysctl_register_oid(&sysctl__debug_nmtrust_passed);
    sysctl_register_oid(&sysctl__debug_nmtrust_elsewhere);
    lilu.onPatcherLoadForce(onPatcherLoad);
}

static const char *bootargOff[] { "-nmtrustoff" };
static const char *bootargDebug[] { "-nmtrustdbg" };
static const char *bootargBeta[] { "-nmtrustbeta" };

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff, arrsize(bootargOff),
    bootargDebug, arrsize(bootargDebug),
    bootargBeta, arrsize(bootargBeta),
    KernelVersion::Sonoma, KernelVersion::Sonoma,    // this copy: macOS 14 only (NullMoth's is for macOS 26)
    pluginStart
};

// kmutil places a kext in a kernel collection only when it has a _kmod_info symbol
extern "C" kern_return_t NMTrust_kern_start(kmod_info_t *, void *);
extern "C" kern_return_t NMTrust_kern_stop(kmod_info_t *, void *);
extern "C" { KMOD_EXPLICIT_DECL(com.nullmoth.NMTrust, "1.0.0", NMTrust_kern_start, NMTrust_kern_stop) }
