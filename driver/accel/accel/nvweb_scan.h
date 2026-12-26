// nvweb_scan.h - see nvweb_scan.cpp. SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <IOKit/IOService.h>
#define NVWEB_HEADS 6
struct NVWebScan {
    uint32_t width, height, pitch, bits, component;
    IOReturn status;
    uint64_t phys, length;
    void *kva;
    uint32_t hClient, hDevice, hMemory, spare;   // the picture as NVIDIA's display code holds it in the RM; 0 = not known
    uint64_t memSize;
};
bool nvwebIsNvda(IOService *fb);
bool nvwebOnItsThread(IOService *fb);           // true on the framebuffer's own work loop
void nvwebRefresh(IOService *fb, unsigned head); // asks the framebuffer again
bool nvwebScan(unsigned head, NVWebScan *out);   // the last answer; false when that output takes no frames
// Lets NVIDIA's device-control service (class NVDC) answer the one question macOS 14 cannot do without: which planes an
// output has. Returns nullptr when it is in place, else why not.
const char *nvwebAnswerPlanes(IOService *pci);
extern int gPlanesState, gPlanesAsked, gPlanesGiven, gPlanesHeads, gPlanesOdd;
// Watches an output and loads a straight colour table when it comes back from off, unplugged or another mode.
void nvwebWatch(IOService *fb, unsigned head);
void nvwebRelight(int how);
class OSData;
OSData *nvwebRegisters(IOService *pci);
extern int gRelightAuto, gRelit, gRelightEvents, gRelightLast;
// Offers rotation for an output (see nvweb_turn.h).
void nvwebTurn(IOService *fb, unsigned head);
extern int gTurnState, gTurnModes, gTurnRefused, gTurnPlain;
int nvwebTurnNow(unsigned head);   // how the output is turned at this moment (kIOScaleRotateFlags)
int nvwebModeCount(unsigned head); // changes with every new mode or picture memory
int nvwebEpoch(unsigned head);     // changes whenever the output's picture memory may have been touched by somebody else
bool nvwebOpened(IOService *fb);   // macOS has opened the output, so NVIDIA's display code can answer
