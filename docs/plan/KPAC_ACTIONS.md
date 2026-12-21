# KPAC_ACTIONS — Post-install actions, driver packages, and Wine bottles

## Summary

kpac today unpacks files and stops. Three use cases need it to do more:

1. **NVIDIA driver** — kernel module, firmware, depmod, modprobe.
2. **Driver discovery** — tell the user what to install for their hardware.
3. **Wine bottles** — create and manage Windows compatibility prefixes.

All three share one design: **declared post-install actions** in the
package sidecar. No arbitrary scripts. Each action type is a known
operation that kpac's install helper performs. This keeps the attack
surface narrow and auditable.

## Decision: Option B (declared actions only)

Each `.kpac.json` sidecar gains an optional `"actions"` array. Each entry
is a typed action the install helper knows how to execute. Unknown action
types are rejected (the package fails to install). There are no
post-install shell scripts, no embedded executables, no eval.

A future Option C (sandboxed scripts for exotic cases) can be added later
if a package genuinely cannot be expressed as declared actions. That work
is not in scope here.

## Action types

### Phase 1: drivers

| Action | When | What it does |
|--------|------|-------------|
| `depmod` | post-install, post-remove | Runs `/sbin/depmod -a` to rebuild the module dependency database. |
| `firmware` | post-install | Copies the package's `lib/firmware/` tree into `/lib/firmware/`. Recorded so removal can clean up. |
| `modprobe` | post-install | Runs `modprobe <name>` for each listed module. Skipped on error (the module works after reboot). |
| `ldconfig` | post-install, post-remove | Runs `ldconfig` to rebuild the shared library cache. |
| `icd_install` | post-install | Copies Vulkan/EGL ICD JSON files to `/etc/vulkan/icd.d/` or `/usr/share/glvnd/egl_vendor.d/`. |
| `icd_remove` | post-remove | Removes the ICD JSON files this package installed. |

### Phase 2: Wine

| Action | When | What it does |
|--------|------|-------------|
| `wine_prefix` | post-install | Creates a Wine prefix at the declared path under the user's home. Runs `wineboot` from the `wine` base package. The template (32-bit, 64-bit, specific DLLs) is declared in the action. |
| `wine_remove` | post-remove | Removes the prefix directory. If the user has saves or data there, the action moves it to Trash instead of deleting. |

### Sidecar format

```json
{
  "name": "nvidia-driver-560",
  "version": "560.35.03-1",
  "depends": [],
  "actions": [
    {"type": "firmware", "tree": "lib/firmware/nvidia"},
    {"type": "depmod"},
    {"type": "modprobe", "modules": ["nvidia", "nvidia-drm", "nvidia-modeset"]},
    {"type": "ldconfig"},
    {"type": "icd_install", "files": [
      "etc/vulkan/icd.d/nvidia_icd.json",
      "usr/share/glvnd/egl_vendor.d/10_nvidia.json"
    ]}
  ]
}
```

Wine app example:

```json
{
  "name": "notepad-plus-plus",
  "version": "8.6.4-1",
  "depends": ["wine"],
  "actions": [
    {"type": "wine_prefix", "path": "Wine/notepadpp", "arch": "win64"}
  ]
}
```

The `path` is relative to `/users/<user>/`. The install helper resolves
it to the signed-in user's home.

### Removal

Every action that changes system state has an inverse. The install helper
records what it did in the package's metadata row (the `actions_done`
column, JSON). On removal, it reads that record and reverses each action:
firmware files are deleted, ICD JSONs are removed, `depmod` and `ldconfig`
are rerun, Wine prefixes are trashed.

## NVIDIA driver package

### What we ship

One kpac per supported NVIDIA driver version, built for kernel 6.6.18.
The stock kernel means every Kanso machine on this release has the same
module ABI. No DKMS, no compile-on-install.

Contents of `nvidia-driver-560.kpac`:

| Path in package | Installed to | Size (approx) |
|----------------|-------------|----------------|
| `lib/modules/6.6.18/extra/nvidia.ko` | `/lib/modules/6.6.18/extra/` | 30 MB |
| `lib/modules/6.6.18/extra/nvidia-drm.ko` | same | 2 MB |
| `lib/modules/6.6.18/extra/nvidia-modeset.ko` | same | 15 MB |
| `lib/modules/6.6.18/extra/nvidia-uvm.ko` | same | 5 MB |
| `lib/firmware/nvidia/560.35.03/` | `/lib/firmware/nvidia/` | 30 MB |
| `usr/lib/libnvidia-glcore.so.560.35.03` | `/usr/lib/` | 80 MB |
| `usr/lib/libnvidia-eglcore.so.560.35.03` | `/usr/lib/` | 30 MB |
| `usr/lib/libGLESv2_nvidia.so.560.35.03` | `/usr/lib/` | 1 MB |
| `usr/lib/libEGL_nvidia.so.560.35.03` | `/usr/lib/` | 2 MB |
| `usr/lib/libnvidia-glvkspirv.so.560.35.03` | `/usr/lib/` | 30 MB |
| `usr/lib/libvulkan_nvidia.so` | `/usr/lib/` | 5 MB |
| `etc/vulkan/icd.d/nvidia_icd.json` | `/etc/vulkan/icd.d/` | 1 KB |
| `usr/share/glvnd/egl_vendor.d/10_nvidia.json` | same | 1 KB |
| `usr/bin/nvidia-modprobe` | `/usr/bin/` | 50 KB |
| `usr/bin/nvidia-smi` | `/usr/bin/` | 2 MB |

**Total: ~230 MB uncompressed, ~120 MB compressed in the kpac.**

This fits in the App Store. It is comparable to a large application.

### What we do NOT ship

- `libGLX_nvidia.so` — no X11.
- `libnvidia-compute` / CUDA runtime — not needed for display.
- `xorg-xserver-video-nvidia` — no X11.
- Kernel module source — we ship the prebuilt `.ko`.

### Building the module

```sh
# From the .run installer (self-extracting archive):
sh NVIDIA-Linux-x86_64-560.35.03.run --extract-only
cd NVIDIA-Linux-x86_64-560.35.03/kernel

# Point at our kernel build tree:
make KERNEL_UNAME=6.6.18 \
     SYSSRC=~/kanso-br/build/linux-6.6.18 \
     SYSOUT=~/kanso-br/build/linux-6.6.18 \
     modules
```

The result is `nvidia.ko`, `nvidia-drm.ko`, `nvidia-modeset.ko`,
`nvidia-uvm.ko`. Sign them with the kpac package key (not the kernel's
module signing key — we don't use module signing).

### NVIDIA + app_server

Open question. app_server draws to `/dev/fb0` (fbdev) or a KMS
framebuffer. The NVIDIA kernel module provides `nvidia-drm` which
registers a DRM device at `/dev/dri/card*`. Whether app_server can use
that depends on:

1. `nvidia-drm` with `modeset=1` provides a KMS framebuffer.
2. `simpledrm` or `efifb` may need to be unloaded first.
3. app_server's KMS backend (future, per CLAUDE.md) would need to open
   the NVIDIA DRM node.

**Testing plan:** Get an NVIDIA card (or borrow one). Boot Kanso with
the driver package installed. Check if `nvidia-drm modeset=1` gives a
`/dev/fb0` or `/dev/dri/card0` that app_server can draw to. If not,
the driver gives Vulkan compute but not display — still useful for apps
that use Vulkan offscreen, but not for the desktop GPU.

The R9 290x is an AMD GCN card (Hawaii), not NVIDIA. It is covered by
the `amdgpu` kernel driver (with `amdgpu.cik_support=1`, already on our
kernel command line) and Mesa's `radeonsi` Gallium driver. It should
work out of the box for OpenGL. Vulkan on it would come from Mesa's
RADV driver, which we don't currently build — adding
`BR2_PACKAGE_MESA3D_VULKAN_DRIVER_RADEON=y` to the defconfig enables it.
That's a one-line change and a rebuild.

## Driver discovery

### `kpac detect-drivers`

New kpac subcommand. Reads `lspci -nn` output, matches PCI
vendor:device IDs against a shipped table at
`/usr/share/kanso/drivers.json`:

```json
[
  {"vendor": "10de", "devices": ["2684","2704","2782","..."],
   "package": "nvidia-driver-560", "name": "NVIDIA GeForce RTX 40/30 series"},
  {"vendor": "10de", "devices": ["1b80","1b81","1c02","..."],
   "package": "nvidia-driver-470", "name": "NVIDIA GeForce GTX 10 series"},
  {"vendor": "1002", "note": "AMD: supported by the built-in amdgpu driver"},
  {"vendor": "8086", "note": "Intel: supported by the built-in i915 driver"}
]
```

Output:
```
Your hardware:
  NVIDIA GeForce RTX 4070 [10de:2786]
    Recommended: nvidia-driver-560
    Install:     kpac install nvidia-driver-560

  Intel Wi-Fi 6 AX200 [8086:2723]
    Supported by the built-in iwlwifi driver (no action needed)
```

### App Store integration

The App Store shows a "Drivers" category. When opened, it runs the same
detection and highlights recommended packages with a badge. The user
clicks Install like any other app.

## Wine bottles

### Base package

`wine` is a kpac that ships the Wine runtime (~400 MB compressed). It
provides `wine`, `wineboot`, `wineserver`, `winetricks`.

### App packages

Each Windows app is a separate kpac that depends on `wine`. Its manifest
declares a `wine_prefix` action. On install:

1. kpac creates `/users/<user>/Wine/<appname>/`.
2. Runs `WINEPREFIX=/users/<user>/Wine/<appname> wineboot --init`.
3. If the package includes a `.exe`, copies it into the prefix.
4. Creates a launcher script at the binary_path in the package row.

The launcher:
```sh
#!/bin/sh
export WINEPREFIX=/users/$KANSO_SESSION_USER/Wine/notepadpp
exec wine "$WINEPREFIX/drive_c/Program Files/Notepad++/notepad++.exe" "$@"
```

On remove, the prefix goes to Trash (preserving user saves/settings).

### Isolation

Wine apps inherit the kpac package's sandbox (JAIL-001). The jail sees
the Wine prefix and the shared folders the package declares capabilities
for (e.g. `/users/<name>/Documents` for a word processor). It does not
see other Wine prefixes or other users' files.

## Implementation order

### Step 1: kpac declared actions (Phase 1)

- Add `actions` parsing to the sidecar loader.
- Implement `depmod`, `firmware`, `modprobe`, `ldconfig`, `icd_install`,
  `icd_remove` in the install helper.
- Record `actions_done` in the package metadata.
- Implement reversal on package removal.
- Tests: install a fake driver package with all action types, verify
  depmod ran, firmware copied, module listed, ldconfig ran, ICD files
  placed. Remove and verify cleanup.

### Step 2: NVIDIA driver kpac

- Download the NVIDIA .run installer for the target version.
- Extract and build the kernel modules against 6.6.18.
- Extract the userspace libs (EGL, GLES, Vulkan, SPIR-V).
- Extract the firmware blobs.
- Write the ICD JSON files.
- Pack as a `.kpac`, write the sidecar with actions, sign.
- Test on real NVIDIA hardware:
  - `nvidia-smi` reports the card.
  - `vulkaninfo` lists the NVIDIA ICD.
  - An EGL app can create a context.
  - app_server display (if nvidia-drm KMS works).

### Step 3: `kpac detect-drivers` and `drivers.json`

- Ship the detection table.
- Implement the subcommand.
- Wire into the App Store UI.

### Step 4: Wine (Phase 2 actions)

- Implement `wine_prefix` and `wine_remove` actions.
- Build and sign the `wine` base package.
- Build and sign one test Windows app (Notepad++ or similar).
- Test: install, launch, use, remove. Verify prefix cleanup.

## Test hardware

- **R9 290x (AMD GCN, Hawaii):** tests the amdgpu path and Mesa radeonsi.
  Add `BR2_PACKAGE_MESA3D_VULKAN_DRIVER_RADEON=y` to the defconfig for
  RADV Vulkan. This card should work now for OpenGL; Vulkan is one config
  line away.
- **NVIDIA card (any GeForce):** tests the proprietary driver package
  path. Needed for step 2.

## Do not

- Do not add shell script execution to kpac packages.
- Do not add DKMS or compile-on-install. The stock kernel means prebuilt
  modules.
- Do not ship CUDA or compute libraries in the display driver package.
- Do not modify the kernel or its module signing.
- Do not force-push.
