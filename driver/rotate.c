// rotate 0|90|180|270: turns the screens on the GTX 1050, the same request System Settings makes.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/graphics/IOGraphicsLib.h>
#include <stdio.h>
#include <stdlib.h>
static int number(io_service_t s, CFStringRef key, int64_t *v)
{
    CFTypeRef n = IORegistryEntryCreateCFProperty(s, key, kCFAllocatorDefault, 0);
    int ok = n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue((CFNumberRef)n, kCFNumberSInt64Type, v);
    if (n) CFRelease(n);
    return ok;
}
int main(int argc, char **argv)
{
    const int angle = argc > 1 ? atoi(argv[1]) : -1;
    const uint32_t how = angle == 0 ? 0 : angle == 90 ? 0x30 : angle == 180 ? 0x60 : angle == 270 ? 0x50 : 1;
    if (how == 1) { puts("use: rotate 0, 90, 180 or 270"); return 2; }
    io_iterator_t it = 0; io_service_t s; int done = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("NVDA"), &it) != KERN_SUCCESS) { puts("no outputs"); return 1; }
    while ((s = IOIteratorNext(it))) {
        int64_t index = -1, pixels = 0, can = 0;
        number(s, CFSTR("IOFBDependentIndex"), &index);
        if (number(s, CFSTR("IOFBCurrentPixelCount"), &pixels) && pixels > 1 && number(s, CFSTR("IOFBProbeOptions"), &can)) {
            if (!(can & 0x400)) printf("   output %lld does not offer rotation\n", index);
            else {
                kern_return_t kr = IOServiceRequestProbe(s, (how << 16) | 0x400);
                printf("   output %lld to %d degrees: 0x%x\n", index, angle, kr);
                if (!kr) done = 1;
            }
        }
        IOObjectRelease(s);
    }
    IOObjectRelease(it);
    if (!done) puts("   nothing was turned");
    return !done;
}
