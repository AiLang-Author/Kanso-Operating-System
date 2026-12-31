# BUILD_IMAGES — How to build Kanso system images

One defconfig builds everything. One command produces both the USB image
and the live ISO. The QEMU dev image is a byproduct of the same build.

## Prerequisites

| Item | Path | Notes |
|------|------|-------|
| Buildroot checkout | `~/buildroot` (or `$BUILDROOT_DIR`) | 2024.02 |
| Kanso repo | `~/kanso-wt/main` | this repository |
| Out-of-tree dir | `~/kanso-br` (or `$KANSO_BR_OUT`) | created by the script |
| Host tools | `gcc`, `make`, `python3`, `xorriso`, `mtools`, `genimage`, `cpio` | Buildroot builds some of these |

## Commands

### Full build (first time or after defconfig changes)

```sh
scripts/kanso-buildroot.sh
```

This runs `make` in the Buildroot out-of-tree directory. On first run it
applies `config/buildroot/configs/kanso_qemu_x86_64_defconfig`. The result
is `~/kanso-br/images/rootfs.ext4` (the QEMU dev image) and the kernel.

### USB image + live ISO

```sh
KANSO_SSH_PUBKEY=/nonexistent/no-key.pub scripts/kanso-buildroot.sh usb
```

This:
1. Merges the defconfig into the existing `.config` (preserving any local
   options).
2. Rebuilds GRUB, util-linux (sfdisk), and Kanso from the worktree.
3. Runs the full Buildroot build.
4. `post-build.sh` runs: installs SSH keys (or none, with the env override),
   writes the console banner, creates `/usr/lib/os-release`.
5. Buildroot makes `rootfs.ext4` and `rootfs.squashfs`.
6. `post-image.sh` runs:
   - Copies `rootfs.ext4` → USB root partition, locks root password,
     writes `/etc/kanso/image-kind` = `usb`, builds microcode cpio,
     creates the GRUB BIOS core, creates the EFI ESP, runs `genimage`
     → `images/kanso-usb.img`.
   - Calls `live-iso.sh`:
     - Builds the static live initrd (`src/kanso/live/init.c`).
     - Builds a live kernel with the patched EFI stub
       (`kanso-live-kernel.py`).
     - Packs squashfs + kernel + initrd + GRUB + ESP into an ISO with
       xorriso → `images/kanso-live.iso`.

**Output files:**
- `~/kanso-br/images/kanso-usb.img` — GPT disk: BIOS boot, ESP, root ext4.
- `~/kanso-br/images/kanso-live.iso` — Hybrid ISO: boots from CD, DVD, or USB.
- `~/kanso-br/images/rootfs.ext4` — QEMU dev image (not for release).

### KANSO_SSH_PUBKEY

**For releases:** always set `KANSO_SSH_PUBKEY=/nonexistent/no-key.pub`.
This prevents any host SSH key from being embedded in the image. Without
it, `post-build.sh` copies `~/.ssh/*.pub` into the target.

**For dev builds:** leave it unset. `post-build.sh` picks up your ed25519
or RSA public key so you can SSH into the QEMU guest.

### Rebuild only the ISO (after fixing live-iso.sh)

```sh
cd ~/kanso-br
BINARIES_DIR=$PWD/images HOST_DIR=$PWD/host BUILD_DIR=$PWD/build \
  TARGET_DIR=$PWD/target BASE_DIR=$PWD \
  .../config/buildroot/board/kanso/pc-x86_64/live-iso.sh
```

### Rebuild Kanso code only (no image rebuild)

Use `scripts/kanso-dev.sh` to cross-build and push changed files into a
running QEMU guest. Seconds, not an image rebuild.

## What the build includes

### Kernel (6.6.18 LTS)

**Kernel policy:** Kanso tracks one Linux LTS branch per release year.
Point-fix updates within that branch (6.6.x → 6.6.y) are taken as they
ship. No non-LTS kernels, no backports from newer branches, no breaking
changes mid-year. The kernel version advances to the next LTS once a year
in December, with a two-week image rebuild + full test gate before it
ships. This pins the Kanso annual release cadence to the kernel bump:
each December release is the only version that may contain breaking
changes (new drivers, removed configs, ABI shifts). Everything between
December releases is stable point-fix only.

Current branch: **6.6 LTS** (EOL Dec 2026). The 2027 release will move
to the next designated LTS (expected 6.12 or its successor).

Six config fragments, applied in order:

| Fragment | Coverage |
|----------|----------|
| `linux.fragment` | Storage (AHCI, NVMe, USB mass storage, virtio), HID, PS/2, HDA sound, fbdev, DRM (amdgpu, radeon, i915, nouveau, virtio-gpu, bochs, simpledrm), EFI stub, iso9660, squashfs-zstd, overlayfs — all =y (built in) |
| `linux-wired.fragment` | 1049 Ethernet drivers as modules. Covers Intel (e1000e, igb, igc, ixgbe, i40e, ice), Realtek (r8169, r8125), Broadcom (tg3, bnxt), Marvell, Mellanox, plus every other mainline NIC |
| `linux-display.fragment` | 56 GPU/framebuffer modules. Matrox, 3Dfx, S3, Cirrus, SiS, Trident, etc. for old PCs. i2c-piix4 for AMD sensor buses. udl for USB DisplayLink |
| `linux-wifi.fragment` | 92 Wi-Fi driver configs. iwlwifi, ath9k, ath10k, ath11k, rt2x00, rtw88, rtw89, mt76, brcmfmac, cfg80211/mac80211/rfkill |
| `linux-sandbox.fragment` | Namespaces, cgroups, seccomp, overlayfs — for JAIL-001 |
| `linux-camera.fragment` | USB Video Class (UVC) webcam |

Two kernel patches, both in the EFI stub:
- `0001-efi-stub-load-live-initrd.patch` falls back to `/EFI/BOOT/initrd` for
  the live ISO.
- `0002-efi-stub-read-cmdline-from-disk.patch` reads `/EFI/BOOT/cmdline.txt`
  when the firmware passes no `root=`. Only an installed disk has that file.

### Firmware (67 entries)

Intel i915, AMD GPU, Radeon, iwlwifi (all generations 3945–6E), Intel
Bluetooth, Realtek (8168/8169/8723/8822/8852), Atheros (6K/7K/9K/10K),
Qualcomm (6174, 9377), MediaTek (MT7601/7610/7921/7922 + BT), Ralink,
Broadcom/Cypress, Intel microcode. `wireless-regdb` for regulatory data.

### Mesa GL

Gallium: radeonsi, r600, iris, crocus, nouveau, virgl, swrast (software
fallback). EGL + GBM + OpenGL ES. No GLX, no Vulkan driver (Intel Vulkan
headers/loader are for future use).

### Userspace

BusyBox (shell, init fallback), Bash, coreutils, util-linux, iproute2,
dropbear (SSH), PostgreSQL, wpa_supplicant, wget, curl, git, Python 3,
nano, vim, tmux, rsync, pciutils, nftables, htop, jq, ripgrep, mandoc,
7-Zip, innoextract,
ca-certificates, dosfstools, sqlite, SDL2.

## Image layout

### kanso-usb.img (GPT)

| Partition | Type | Offset | Size | Contents |
|-----------|------|--------|------|----------|
| (MBR) | protective | 0 | 512B | GRUB boot.img in first 440 bytes |
| biosboot | BIOS boot (21686148) | 1M | 1M | GRUB i386-pc core.img |
| esp | EFI System (C12A7328) | 2M | 128M | bzImage, BOOTX64.EFI, microcode.cpio |
| root | Linux filesystem | 130M | ~2G | rootfs ext4, PARTUUID 52454e4b-2222... |

Boot path:
- **BIOS:** MBR → biosboot core.img → `search --file /bzImage` → linux/boot
- **UEFI:** firmware → ESP BOOTX64.EFI (kernel EFI stub) → `root=PARTUUID=...`

### kanso-live.iso (hybrid MBR)

| Item | Location |
|------|----------|
| `/live/vmlinuz` | Live kernel with EFI stub initrd patch |
| `/live/initrd` | microcode.cpio + init.cpio (static C, mounts squashfs+overlay) |
| `/live/root.squashfs` | The rootfs, zstd-compressed |
| `/boot/grub/grub.cfg` | Embedded, silent, no menu |
| `/boot/grub/grub-eltorito.img` | BIOS El Torito boot |
| Appended partition 2 | EFI ESP (BOOTX64.EFI + initrd) |

Boot path:
- **BIOS CD:** El Torito → grub-eltorito.img → linux/initrd/boot
- **BIOS USB:** MBR (boot_hybrid.img, partition 1 active) → grub-eltorito.img
- **UEFI:** firmware → appended ESP → BOOTX64.EFI (EFI stub loads /EFI/BOOT/initrd)

## Files

| Path | Purpose |
|------|---------|
| `scripts/kanso-buildroot.sh` | Entry point. Wraps `make -C ~/buildroot O=~/kanso-br` |
| `config/buildroot/configs/kanso_qemu_x86_64_defconfig` | The single defconfig |
| `config/buildroot/board/kanso/qemu-x86_64/post-build.sh` | Runs in target/: SSH keys, banner, os-release |
| `config/buildroot/board/kanso/qemu-x86_64/check-system-owner.sh` | Fakeroot: refuses non-root files outside /home,/tmp,/users |
| `config/buildroot/board/kanso/qemu-x86_64/live-image-kind.sh` | Fakeroot: writes /etc/kanso/image-kind=live |
| `config/buildroot/board/kanso/qemu-x86_64/write-base-provides.sh` | Fakeroot: writes shared-lib provides for kpac |
| `config/buildroot/board/kanso/pc-x86_64/post-image.sh` | Builds kanso-usb.img, then calls live-iso.sh |
| `config/buildroot/board/kanso/pc-x86_64/live-iso.sh` | Builds kanso-live.iso |
| `config/buildroot/board/kanso/pc-x86_64/patches/linux/` | Kernel patches (EFI stub initrd) |
| `scripts/kanso-grub-embed.sh` | Writes boot.img + core.img for BIOS boot |
| `scripts/kanso-live-kernel.py` | Patches kernel for live boot (EFI stub command line) |
| `src/kanso/live/init.c` | Static initrd: mounts squashfs, overlayfs, pivot_root |
| `config/buildroot/board/kanso/qemu-x86_64/linux*.fragment` | Kernel config fragments |
| `config/buildroot/board/kanso/qemu-x86_64/rootfs_overlay/` | Files copied into the rootfs (signing key, etc.) |
