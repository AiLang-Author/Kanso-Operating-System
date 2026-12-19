# Grok brief: the NVIDIA driver in the image

Nobody who downloads Kanso should have to hunt for a GPU driver. The image already carries Mesa for AMD (radeonsi, RADV), Intel (iris, crocus, ANV, hasvk), and old NVIDIA (nouveau GL), plus lavapipe. NVIDIA gets the proprietary driver, in the image, picked at boot. The owner asked for the blob, not NVK.

This runs on the dev host (`~/buildroot`, output `~/kanso-br`). Disk there is tight: about 9 GB free. Delete the extracted `.run` tree after the package installs.

## What already exists

- Buildroot 2024.02's `nvidia-driver` package is 390.151. Too old: no current GPUs, no Vulkan 1.3, no DXVK. Do not use it.
- `config/buildroot/external.mk` already ships the `nvidia/` firmware directory for nouveau.
- app_server draws through fbdev (`LinuxFBHWInterface.cpp`). The NVIDIA DRM module gives a `/dev/fb0` with `modeset=1 fbdev=1`.
- Mesa is built without libglvnd today. It provides `libEGL`/`libGL` itself.

## The package: `config/buildroot/package/kanso-nvidia`

1. **Version.** The newest release of the 580 branch, the last branch that still drives Maxwell, Pascal, and Volta as well as Turing through Blackwell. Pin the version and the sha256 of `NVIDIA-Linux-x86_64-<ver>.run`. If a newer branch keeps Maxwell to Volta, report it and ask before switching.
2. **Extract** with `sh NVIDIA-Linux-x86_64-<ver>.run --extract-only` on the host.
3. **Kernel modules** with Buildroot's `kernel-module` infrastructure against the image's Linux 6.6.18, both sets:
   - `kernel-open/` (MIT/GPL) into `/lib/modules/<kver>/kernel/drivers/video/nvidia-open/`. Turing and newer. Blackwell needs these.
   - `kernel/` (proprietary) into `.../nvidia/`. Maxwell, Pascal, Volta.
   - Run `depmod` for the image kernel.
4. **Userspace, the smallest set that gives EGL, GLES, GL, Vulkan, and GBM:**
   `libnvidia-glcore`, `libnvidia-eglcore`, `libnvidia-glsi`, `libnvidia-tls`, `libnvidia-gpucomp`, `libnvidia-glvkspirv`, `libnvidia-allocator`, `libEGL_nvidia`, `libGLESv2_nvidia`, `libGLESv1_CM_nvidia`, `libGLX_nvidia` (the Vulkan ICD library), `libnvidia-egl-gbm`, `gbm/nvidia-drm_gbm.so`, `libnvidia-ml` and `nvidia-smi`. Plus the JSON files: glvnd EGL vendor `10_nvidia.json`, Vulkan `nvidia_icd.json`, EGL external platform `15_nvidia_gbm.json`. Plus the GSP firmware (`gsp_tu10x.bin`, `gsp_ga10x.bin`) in `/lib/firmware/nvidia/<ver>/`.
   Leave out CUDA, OptiX, NVENC/NVDEC, the X driver, `nvidia-settings`, and the 32-bit libraries. List the size of what goes in and what was left out.
5. **Select it** from the defconfig. Write THIRD_PARTY.md entries for the blob and the open modules.

## libglvnd

NVIDIA's EGL and GL are glvnd vendors. Turn on `BR2_PACKAGE_LIBGLVND` so Mesa installs as a vendor too (`libEGL_mesa`, `libGLX_mesa`) and glvnd's `libEGL.so.1`, `libGLESv2.so.2`, `libGL.so.1` dispatch to whichever driver owns the device. The sonames do not change, so nothing relinks. Verify in QEMU (Mesa vendor): GLTeapot, Kanso3d, Iceweasel WebGL, MediaPlayer video, and `eglinfo` all still work. Report anything that breaks before going on.

## Picking the driver at boot

Find out who loads GPU modules today (AOS Init, `DeviceBroker.ailang`, modalias; there is no udev). Then:
1. Read the PCI ID of every NVIDIA display device (`/sys/bus/pci/devices/*/vendor` = `0x10de`, class `0x03xxxx`).
2. Look it up in the `supported-gpus/supported-gpus.json` that the `.run` ships, installed to `/usr/share/nvidia/`. Listed with the `kernelopen` feature → load `nvidia-open`. Listed without it → load the proprietary `nvidia`. Not listed (Fermi, Kepler) → nouveau, as today.
3. Load `nvidia`, `nvidia-modeset`, then `nvidia-drm modeset=1 fbdev=1`, before app_server starts. nouveau stays unloaded for that device.
4. Log the choice on the serial console: `[INIT] gpu 10de:xxxx nvidia-open 580.xx` or `... nouveau`.

## Image size

The root filesystem is 2 GB with about 280 MB free after Vulkan. The blob plus GSP firmware needs well over that. Raise the root partition in `board/kanso/pc-x86_64/post-image.sh` and `BR2_TARGET_ROOTFS_EXT2_SIZE` together (proposal: 4 GB). Partitions 1 and 2 stay where they are. Report the new `.img` and `.img.xz` sizes. Machines already installed are not touched by this.

## Ask the owner before publishing an image with it

- NVIDIA's license (the `LICENSE` file in the `.run`) on redistributing the driver inside an OS image.
- Shipping a prebuilt proprietary `nvidia.ko` built for our kernel. Distributions differ on this (some ship prebuilt, some build on the user's machine).
Put both questions, quoting the license text, in the report. Build and test meanwhile; just do not publish.

## Check

- The image builds; `vulkaninfo --summary` on QEMU still lists lavapipe; GL apps still work through glvnd (above).
- On a real NVIDIA machine the owner names: boot reaches the desktop on `/dev/fb0` from nvidia-drm, the serial log shows the chosen driver, `nvidia-smi` lists the GPU, `vulkaninfo --summary` lists the NVIDIA GPU, `eglinfo` shows the NVIDIA vendor.
- On the AMD PC (10.42.0.240): nothing changes; RADV and radeonsi still load.

Commit in small steps on main, push, and stop for the owner's license answer before any release.
