// Changes the resolution of the external screens for three seconds and puts it back, which makes the driver set them up anew.
#include <CoreGraphics/CoreGraphics.h>
#include <stdio.h>
#include <unistd.h>
int main(void)
{
    CGDirectDisplayID d[16]; uint32_t n = 0; int done = 0;
    if (CGGetOnlineDisplayList(16, d, &n) != kCGErrorSuccess) { puts("no list of screens"); return 1; }
    for (uint32_t i = 0; i < n; i++) {
        if (CGDisplayIsBuiltin(d[i])) continue;
        CGDisplayModeRef now = CGDisplayCopyDisplayMode(d[i]), other = NULL;
        CFArrayRef all = CGDisplayCopyAllDisplayModes(d[i], NULL);
        for (CFIndex k = 0; now && all && k < CFArrayGetCount(all); k++) {
            CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, k);
            size_t w = CGDisplayModeGetPixelWidth(m);
            if (!CGDisplayModeIsUsableForDesktopGUI(m) || w == CGDisplayModeGetPixelWidth(now) || w < 1024) continue;
            if (!other || w > CGDisplayModeGetPixelWidth(other)) other = m;
        }
        if (other) {
            CGError a = CGDisplaySetDisplayMode(d[i], other, NULL); sleep(3);
            CGError b = CGDisplaySetDisplayMode(d[i], now, NULL); sleep(2);
            printf("screen 0x%x: %zux%zu and back -> %d %d\n", d[i], CGDisplayModeGetPixelWidth(other), CGDisplayModeGetPixelHeight(other), a, b);
            done = 1;
        } else printf("screen 0x%x: no other resolution\n", d[i]);
        if (all) CFRelease(all);
        if (now) CGDisplayModeRelease(now);
    }
    if (!done) puts("nothing changed");
    return done ? 0 : 1;
}
