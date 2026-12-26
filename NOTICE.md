# Where the parts come from

| Part | Source | Licence |
|---|---|---|
| `driver/accel`, `driver/bridge`, `driver/trust` | [nullmoth/nvidia-macos-driver](https://github.com/nullmoth/nvidia-macos-driver), changed in December 2026 for macOS 14.8.2, NVIDIA's 387 web driver and the GTX 1050. The `nvweb_*` files are new | GPL-3.0-only |
| `driver/accel/nv`, `driver/bridge/nv` | NVIDIA open GPU kernel modules, headers only | MIT (see each file) |
| `driver/trust/lilu` | [Lilu](https://github.com/acidanthera/Lilu) | BSD-3-Clause |
| `driver/trust/sdk` | [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) | APSL-2.0 |
| `driver/Library/GPUBundles/nvmtl/libvulkan_nouveau.dylib` | Mesa 26.3.0-rc3 NVK, built from `90a959eb` with `nvk/nvk-gtx1050.patch` (NullMoth's NVK patches and the changes for the 387 driver) | MIT; the built file as a whole is GPL-3.0-only, because `nvk_screen.c` and `nvweb_screen.h` are |
| `driver/Library/GPUBundles/NVMTLDriver.bundle/.../air-runtime/libLLVM.dylib` | LLVM 21.1.8 | Apache-2.0 with LLVM exceptions |
| `screen3` | new; protocol, resolution codes and colour conversion follow [ms912x](https://github.com/rhgndf/ms912x) | GPL-2.0-only |

## Not in this repository

- **NVIDIA's web driver.** `driver/gtx1050-sonoma.sh` downloads it from NVIDIA and checks it. It stays under NVIDIA's licence.
- **NullMoth's Metal plugin 3.4.1.** `driver/get-plugin.sh` downloads it from NullMoth's release and checks it. That release is under the **PolyForm Noncommercial License 1.0.0**, so this setup as a whole is **for noncommercial use only**. The script changes one jump at 0x4bed on your Mac.
- **Any graphics card BIOS.** Use a dump of your own card.
