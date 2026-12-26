# The Vulkan driver

`nvk-gtx1050.patch` is the whole difference between Mesa `90a959eb` (26.3.0-rc3) and the source of `driver/Library/GPUBundles/nvmtl/libvulkan_nouveau.dylib`. It contains NullMoth's NVK patches for macOS plus the changes for NVIDIA's 387 driver, marked `gtx10`, and `nvk_screen.c`, which copies the finished frame into the screen memory on the card. That file and `nvweb_screen.h` are GPL-3.0-only, the rest is MIT.

```bash
git clone https://gitlab.freedesktop.org/mesa/mesa.git && cd mesa
git checkout 90a959eb
patch -p1 < ../nvk-gtx1050.patch
# NVIDIA's headers are looked up here:
git clone -b 610.57.04 --depth 1 https://github.com/NVIDIA/open-gpu-kernel-modules src/nouveau/vulkan/nvkmd/nvrm/open-gpu-kernel-modules
```

NullMoth's [`build/build_nvk.sh`](https://github.com/nullmoth/nvidia-macos-driver/blob/main/build/build_nvk.sh) shows a build on a Mac. The file here was cross-compiled on Linux with these options:

```bash
meson setup build . --cross-file=<your macOS x86_64 cross file> -Dbuildtype=release -Db_ndebug=true \
  -Dvulkan-drivers=nouveau -Dgallium-drivers= -Dplatforms= -Degl=disabled -Dglx=disabled -Dglvnd=disabled \
  -Dllvm=disabled -Dmesa-clc=system -Dshared-glapi=disabled -Dvulkan-layers= -Dtools= -Dbuild-tests=false \
  -Dexpat=disabled -Dzstd=disabled -Dlibunwind=disabled -Dlmsensors=disabled -Dvalgrind=disabled \
  -Dxlib-lease=disabled -Dgallium-rusticl=false -Dspirv-tools=disabled
```
