// nvweb_screen.h - how the Vulkan driver, inside WindowServer, puts a finished frame on NVIDIA's screen without it leaving the
// card. The same file is used by NVAccel, the bridge (NVRMLegacy) and Mesa's NVK. SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>
#define NVWEB_ESC_SCREEN 0xE9u            // the bridge's escape number for struct NVWebScreen
#define NVWEB_SHARE_SCREEN 0xffffff00u    // in the driver's import record: not a surface but the picture memory of output (& 0xff)
#define NVWEB_FN_SCREEN  "nvwebScreen"    // NVAccel::callPlatformFunction, p1 = struct NVWebScreen *
enum { kScreenAsk = 1,        // is this surface one that macOS shows on an output? fills in the output and its picture
       kScreenOpen = 2,       // from a program: give my RM client (hClient, hDevice) the picture memory of `head` as hMemory.
                              // from the bridge to NVAccel: whose is it?
       kScreenShown = 3,      // ... now; trust 1 = and only there, its normal memory was not written
       kScreenCopied = 4,     // the surface's normal memory holds its newest frame again
       kScreenBegin = 5 };    // the picture memory is about to be written (only said while pixels are still being compared)
enum { kScreenYes = 0, kScreenNo = 1, kScreenOld = 2, kScreenOff = 3, kScreenRefused = 4 };
enum { kDidDirect, kDidKept, kDidFull, kDidBack, kDidFailed, kDidError, kDidDirectUs, kDidFullUs };
struct NVWebScreen {
    uint32_t op, status;
    uint32_t surface, head;
    int32_t  epoch, trust;    // epoch: changes with every mode; trust: 1 = pixels were compared and match, 0 = not yet, -1 = never
    uint32_t width, height, pitch;
    uint32_t hClient, hDevice, hMemory;
    uint64_t size;            // bytes of the picture memory, whole pages
    uint64_t frames;          // shown this way so far
    uint32_t level;           // 1 = shown frames only, 2 = pictures macOS only draws with stay on the card as well
    uint32_t spare;
    uint64_t did[8];          // with kScreenAsk, for the report: kDid...
    // ... and one of the big pictures it knows, another one each time: place, surface, size, format, how often finished, how often through normal
    // memory, and what it is: bit 0 shown, 1 regular, 2 behind; bits 8-15 how often another texture took it over
    uint32_t row, rowId, rowSize, rowFormat, rowOuts, rowFull, rowIs, rowSpare;
};
