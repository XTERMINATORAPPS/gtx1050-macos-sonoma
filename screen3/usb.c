// SPDX-License-Identifier: GPL-2.0-only
// USB through macOS's own library, no kernel extension
#include "chip.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
static IOUSBDeviceInterface500 **dev;
static IOUSBInterfaceInterface500 **intf;
static int opened, speed, via_intf;
static UInt8 pipe_out;
static void *plugin(io_service_t s, CFUUIDRef type, CFUUIDRef id) {
    IOCFPlugInInterface **p = NULL; SInt32 score = 0; void *o = NULL;
    IOReturn r = IOCreatePlugInInterfaceForService(s, type, kIOCFPlugInInterfaceID, &p, &score);
    if (r || !p) { say("USB: no interface (0x%x)", r); return NULL; }
    (*p)->QueryInterface(p, CFUUIDGetUUIDBytes(id), (LPVOID *)&o);
    IODestroyPlugInInterface(p);
    return o;
}
void usb_close(void) {
    if (intf) { (*intf)->USBInterfaceClose(intf); (*intf)->Release(intf); intf = NULL; }
    if (dev) { if (opened) (*dev)->USBDeviceClose(dev); (*dev)->Release(dev); dev = NULL; }
    opened = 0;
}
int usb_speed(void) { return speed; }
static int find_pipe(void) {
    IOUSBFindInterfaceRequest q = {kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare, kIOUSBFindInterfaceDontCare};
    io_iterator_t it = 0; io_service_t s; int res = -1;
    IOReturn r = (*dev)->CreateInterfaceIterator(dev, &q, &it);
    if (r) { say("USB: interfaces 0x%x", r); return r; }
    while ((s = IOIteratorNext(it))) {
        IOUSBInterfaceInterface500 **i = res ? plugin(s, kIOUSBInterfaceUserClientTypeID, kIOUSBInterfaceInterfaceID500) : NULL;
        IOObjectRelease(s);
        if (!i) continue;
        UInt8 cls = 0, num = 0, n = 0;
        (*i)->GetInterfaceClass(i, &cls); (*i)->GetInterfaceNumber(i, &num);
        if (cls != 0xff) { (*i)->Release(i); continue; }
        if ((r = (*i)->USBInterfaceOpen(i))) { say("USB: picture interface %d is in use by another program (0x%x)", num, r); (*i)->Release(i); res = r; continue; }
        (*i)->GetNumEndpoints(i, &n);
        for (UInt8 p = 1; p <= n && res; p++) {
            UInt8 dir, ep, type, iv; UInt16 max;
            if (!(*i)->GetPipeProperties(i, p, &dir, &ep, &type, &max, &iv) && dir == kUSBOut && type == kUSBBulk) {
                intf = i; pipe_out = p; res = 0;
                say("USB: picture goes to interface %d, endpoint %d, %d bytes a packet", num, ep, max);
            }
        }
        if (res) { (*i)->USBInterfaceClose(i); (*i)->Release(i); }
    }
    IOObjectRelease(it);
    if (res) say("USB: no way in for the picture");
    return res;
}
static io_service_t find(void) {
    CFMutableDictionaryRef m = IOServiceMatching("IOUSBHostDevice");
    int vid = 0x534d, pid = 0x6021;
    CFNumberRef v = CFNumberCreate(NULL, kCFNumberIntType, &vid), p = CFNumberCreate(NULL, kCFNumberIntType, &pid);
    CFDictionarySetValue(m, CFSTR("idVendor"), v); CFDictionarySetValue(m, CFSTR("idProduct"), p);
    CFRelease(v); CFRelease(p);
    return IOServiceGetMatchingService(0, m);
}
void usb_wait(int ms) { usleep((useconds_t)ms * 1000); }
// only a disk that hangs under the adapter itself and is smaller than 32 MB
static int drive(io_service_t s, char name[32]) {
    CFTypeRef n = IORegistryEntrySearchCFProperty(s, kIOServicePlane, CFSTR("BSD Name"), NULL, kIORegistryIterateRecursively);
    CFTypeRef z = IORegistryEntrySearchCFProperty(s, kIOServicePlane, CFSTR("Size"), NULL, kIORegistryIterateRecursively);
    long long size = 0; int ok = 0;
    if (n && z && CFGetTypeID(n) == CFStringGetTypeID() && CFGetTypeID(z) == CFNumberGetTypeID() && CFNumberGetValue(z, kCFNumberLongLongType, &size)
        && CFStringGetCString(n, name, 32, kCFStringEncodingUTF8)) ok = !strncmp(name, "disk", 4) && size > 0 && size < 32 << 20;
    if (n) CFRelease(n);
    if (z) CFRelease(z);
    return ok;
}
void usb_drive_away(void) {
    io_service_t s = find(); char name[32] = "";
    if (!s) return;
    int have = drive(s, name);
    for (int i = 0; i < 6 && !have; i++) { usb_wait(500); have = drive(s, name); }        // just plugged in: it takes a moment to appear
    IOObjectRelease(s);
    if (!have) return;                                                                    // already hidden
    usb_wait(1500);
    pid_t p; int st = -1; char *a[] = {"/usr/sbin/diskutil", "unmountDisk", name, NULL};
    posix_spawn_file_actions_t f; posix_spawn_file_actions_init(&f); posix_spawn_file_actions_addopen(&f, 1, "/dev/null", 1, 0);
    if (!posix_spawn(&p, a[0], &f, NULL, a, environ)) waitpid(p, &st, 0);
    posix_spawn_file_actions_destroy(&f);
    say("the adapter's own small drive (%s) was unmounted%s", name, st ? ": not possible, going on" : "");
}
int usb_open(void) {
    io_service_t s = find();
    if (!s) return 1;
    dev = plugin(s, kIOUSBDeviceUserClientTypeID, kIOUSBDeviceInterfaceID500);
    IOObjectRelease(s);
    if (!dev) return -1;
    IOReturn r = (*dev)->USBDeviceOpen(dev);
    opened = !r;
    if (r) say("USB: device not opened (0x%x), going on", r);      // control requests work without it
    UInt8 sp = 0, cfg = 0;
    (*dev)->GetDeviceSpeed(dev, &sp); speed = sp >= 3 ? 3 : sp == 2 ? 2 : 1;
    (*dev)->GetConfiguration(dev, &cfg);
    if (!cfg) {
        IOUSBConfigurationDescriptorPtr c = NULL;
        r = (*dev)->GetConfigurationDescriptorPtr(dev, 0, &c);
        if (!r && c) r = (*dev)->SetConfiguration(dev, c->bConfigurationValue);
        if (r) { say("USB: configuration 0x%x", r); usb_close(); return -1; }
    }
    via_intf = 0;
    r = find_pipe();
    if (r) { usb_close(); return -1; }
    return 0;
}
int usb_report(int in, uint8_t d[8]) {
    IOUSBDevRequestTO q = {0};
    q.bmRequestType = in ? 0xa1 : 0x21; q.bRequest = in ? 1 : 9; q.wValue = 0x300; q.wIndex = 0; q.wLength = 8; q.pData = d;
    q.noDataTimeout = q.completionTimeout = 1000;
    if (!dev || !intf) return -1;
    IOReturn r = via_intf ? (*intf)->ControlRequestTO(intf, 0, &q) : (*dev)->DeviceRequestTO(dev, &q);
    if (r && !via_intf) {
        IOReturn r2 = (*intf)->ControlRequestTO(intf, 0, &q);
        if (!r2) { via_intf = 1; say("USB: commands go through the interface (0x%x)", r); }
        r = r2 ? r : 0;
    }
    return r;
}
int usb_send(uint8_t *d, size_t n) {
    if (!intf) return -1;
    IOReturn r = (*intf)->WritePipeTO(intf, pipe_out, d, (UInt32)n, 2000, 5000);
    if (r) { say("USB: picture not sent (0x%x), %zu bytes", r, n); (*intf)->ClearPipeStallBothEnds(intf, pipe_out); }
    return r;
}
