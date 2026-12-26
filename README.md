# GTX 1050 on macOS Sonoma, with Metal and a working HDMI port

An experimental driver setup that brings the NVIDIA GTX 1050 of a hackintosh laptop back to life on **macOS 14.8.2 Sonoma**: the HDMI port that is wired to the NVIDIA card shows an extended desktop, drawn by the card itself through Metal.

It also contains **[Screen3](screen3/)**, a small app that adds one more screen through a cheap USB to HDMI/VGA adapter (MacroSilicon `534D:6021`).

| Works | Measured or seen |
|---|---|
| HDMI desktop drawn by the GTX 1050 | about 58–59 of 60 frames a second while moving a window |
| Metal device on the card | Metal test passes |
| Picture from the login screen on | yes |
| Unplug, replug, swap screens without restarting | yes |
| Rotation in System Settings | yes, at full resolution |
| Sound over HDMI | yes |
| Start from the SSD, without the USB stick | yes |
| Third screen over USB (Screen3) | yes, about 7 full 1080p pictures a second |

> **This is a hobby project, tested on one computer.** It loads old, unsupported kernel drivers and lowers macOS security (SIP partly off, Secure Boot model disabled). Do not use it on a machine you depend on. Have a backup and a bootable OpenCore USB stick. No warranty of any kind.

## What it was made on

- Dell G3 15 3590: Intel UHD 630 + GTX 1050 3 GB (`10de:1c91`, GP107), HDMI wired to the NVIDIA card
- macOS 14.8.2, build **23J126**. The installer refuses every other build, because the kernel tables only fit that one
- OpenCore with Lilu
- Two 1080p screens: Samsung C24F390 and S22F350

Other Pascal cards may work after changes, but nobody has tried. **Do not install macOS updates** while you use this.

## Known limits

- Apps draw on the Intel GPU. Only WindowServer uses the GTX (see `driver/Library/GPUBundles/nvmtl-allow.txt`)
- No CUDA, no video encoding through the card
- Lower resolutions do not work while the screen is rotated
- 1440p, 4K and more than 60 Hz are untested
- Sleep and wake, and long-term stability, have not been tested properly
- The battery runs down faster, because the card stays on

## Install

You need Apple's Command Line Tools (`xcode-select --install`) and a **USB stick with a working copy of your OpenCore EFI**. Everything is tried from the stick first, so your normal EFI stays as it is. `/Volumes/USB` below is the name of your stick.

**1. Prepare the stick and start from it**

```bash
cd driver
sudo bash gtx1050-sonoma.sh efi /Volumes/USB
```

This makes a backup of the config, lowers SIP, and switches off the settings that turn the NVIDIA card off. On laptops the driver may also need the card's own BIOS. Dump it from your own card (it is never flashed):

```bash
sudo bash gtx1050-sonoma.sh vbios your-card.rom /Volumes/USB
```

Restart and start from the stick.

**2. NVIDIA's display driver**

```bash
sudo bash gtx1050-sonoma.sh check      # tests everything, installs nothing
sudo bash gtx1050-sonoma.sh install    # downloads NVIDIA's web driver 387.10.10.10.40.140 from NVIDIA
```

Allow the drivers in System Settings > Privacy & Security, and restart from the stick.

**3. Metal and the desktop on HDMI**

```bash
sudo bash run.sh install /Volumes/USB  # builds, checks and installs; also fetches the Metal plugin
```

Restart from the stick, then:

```bash
sudo bash run.sh hdmi                  # starts the HDMI screen (logs you out once)
sudo bash run.sh auto on               # start it by itself at every startup
```

**4. Start from the SSD**, only when everything above works:

```bash
sudo bash run.sh ssd /Volumes/USB      # backs up the SSD's EFI, copies, reads every file back
sudo bash run.sh ssd undo              # puts the old one back
```

Other commands: `test`, `fps`, `sound`, `replug`, `rotate 0|90|180|270`, `report`, `uninstall`.

**If the Mac does not start:** start from the stick and run `sudo bash run.sh uninstall /Volumes/USB` or `sudo bash run.sh ssd undo`.

## Screen3: another screen over USB

For adapters with the MacroSilicon chip `534D:6021` ("usb extscreen", "msusb video"). It is a normal menu bar app: no kernel extension, no sudo, nothing in the EFI. It does not need the GTX driver.

```bash
cd screen3
bash run.sh test       # colour bars straight to the adapter
bash run.sh install    # builds and starts the app
bash run.sh auto on    # start it at login
```

Allow **Screen Recording** when macOS asks, then run `bash run.sh restart`. The icon in the menu bar has the rotation menu. macOS shows its purple sharing icon while the app runs, because it reads the picture of that one desktop; nothing leaves the Mac.

USB 2 is the limit: good for chat, notes or a file list, not for video. The first time a program talks to the adapter, it hides its small installer drive and reconnects by itself. That is normal.

## How it works

```
WindowServer -> Metal plugin -> NVK (Vulkan) -> NVRMLegacy -> NVIDIA's 2018 web driver -> GTX 1050 -> HDMI
```

- **NVIDIA's last web driver (387)** still loads on Sonoma and can run the card and its HDMI port, but it has no Metal for this system
- **NVRMLegacy** lets programs reach that old driver safely
- **NVK**, Mesa's open Vulkan driver, was taught to talk to it (`nvk/`)
- **NVAccel** presents the card to macOS as an accelerator, and **NullMoth's Metal plugin** turns Metal into Vulkan
- **NMTrust**, a Lilu plugin, lets only the listed files through macOS's code checks, and adds the card's sound part to Apple's audio driver
- The finished frame is copied **on the card** into NVIDIA's screen memory, which uses 16-GOB block-linear tiles. An early version wrote it line by line and got diagonal stripes; going through the Mac's memory instead gave 17–30 frames a second

## Repository

| Folder | Content | Licence |
|---|---|---|
| `driver/` | kernel parts, installer, tools | GPL-3.0-only |
| `nvk/` | changes to Mesa's NVK | MIT, except two new files under GPL-3.0-only (`nvk_screen.c`, `nvweb_screen.h`) |
| `screen3/` | the USB screen app | GPL-2.0-only, a separate program |
| `licenses/` | licences of the parts used | |

Details are in [NOTICE.md](NOTICE.md).

## Credits

- **[NullMoth](https://github.com/nullmoth/nvidia-macos-driver)**: the accelerator, the bridge, NMTrust, the Metal plugin and the original idea for old cards. Without that project this one would not exist
- **[Mesa NVK](https://docs.mesa3d.org/drivers/nvk.html)**, LLVM, and **[Lilu](https://github.com/acidanthera/Lilu)** by vit9696 and Acidanthera
- **[ms912x](https://github.com/rhgndf/ms912x)** by Ho Jie Feng: the protocol of the USB adapter

Not affiliated with NVIDIA, Apple, NullMoth or MacroSilicon. Trademarks belong to their owners. Please do not ask the projects above for support with this.
