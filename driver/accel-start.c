// accel-start [screens]: asks the bridge to create the accelerator, with NVIDIA's outputs or without. Root only. 0 = it runs.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <stdio.h>
#include <string.h>

static int have(const char *cls) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(cls));
    if (s) IOObjectRelease(s);
    return s != 0;
}
int main(int argc, char **argv) {
    const int screens = argc > 1 && !strcmp(argv[1], "screens");
    if (have("NVAccel")) { printf("   already running\n"); return 0; }
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NVRMLegacy"));
    if (!s) { printf("   STOP: the bridge is not loaded\n"); return 1; }
    const void *k[2] = { CFSTR("start-accelerator"), CFSTR("screens") }, *v[2] = { kCFBooleanTrue, kCFBooleanTrue };
    CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, screens ? 2 : 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    kern_return_t kr = IORegistryEntrySetCFProperties(s, d);
    CFRelease(d); IOObjectRelease(s);
    if (kr) {
        printf("   STOP: the accelerator did not start (0x%08x%s)\n", kr,
               kr == kIOReturnNotFound ? ", its kext is not loaded" : kr == kIOReturnExclusiveAccess ? ", it was already tried since the last restart"
               : kr == kIOReturnUnsupported ? ", the old bridge is loaded" : "");
        return 1;
    }
    if (!have("NVAccel")) { printf("   STOP: it said yes but is not there\n"); return 1; }
    printf("   running\n");
    return 0;
}
