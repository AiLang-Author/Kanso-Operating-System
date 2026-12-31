# Kanso on a real PC

The USB image is `images/kanso-usb.img` (buildroot output, not in git).
The live ISO is `images/kanso-live.iso`, in the same directory. It boots from
CD, DVD, a USB stick, or QEMU, on BIOS and UEFI. The system on the disc is a
zstd squashfs. A small initramfs finds the disc, mounts that squashfs
read-only, and layers a tmpfs over it. Writes last until shutdown.
`/etc/kanso/image-kind` is `live` on the ISO and `usb` on the disk image.
One kernel and one root filesystem feed both QEMU and the PC. `run-qemu.sh`
without `--pc` still boots `rootfs.ext4` with `-kernel` and virtio. That
file keeps the empty root password. The USB image does not. `--usb` on that
script is still the named xHCI controller the mount tests use. The hardware
image is `--pc`.

## Disk layout

GPT, disk GUID `52454e4b-3333-4333-8333-333333333333`.

| # | name | type | start | size | PARTUUID |
|---|------|------|-------|------|----------|
| 1 | BIOS boot | `21686148-6449-6E6F-744E-656564454649` | 1 MiB | 1 MiB | `52454e4b-0000-4000-8000-000000000001` |
| 2 | ESP (FAT) | EFI System | 2 MiB | 128 MiB | `52454e4b-1111-4111-8111-111111111111` |
| 3 | root (ext4) | Linux filesystem | 130 MiB | rest of the image (2.5 GiB filesystem) | `52454e4b-2222-4222-8222-222222222222` |

The root is GPT partition 3. Partition 1 has no filesystem: the hidden BIOS
`core.img` is stored there, and `boot.img` is patched into the image file
at LBA 0 (the first 440 bytes only, so the protective MBR stays). The lane
text calls the root "the second partition". It is the second filesystem.
The BIOS boot partition is why there are three GPT entries. The ESP holds a
120 MiB FAT filesystem inside the 128 MiB partition.

## Boot

One image boots both ways. Neither path shows a bootloader.

UEFI loads the kernel directly. `EFI/BOOT/BOOTX64.EFI` on the ESP is the
kernel EFI stub, the same file as `/bzImage`. There is no GRUB and no
`grub.cfg` on the ESP. The removable path uses the built-in command line
below. `CONFIG_CMDLINE_OVERRIDE` is off, so a later command line is appended
and the last `root=` wins. QEMU `-append` still overrides the USB root, and
an installed disk passes its own `root=` from an EFI boot entry. The entry
lives in the computer, so the installer also writes the same line to
`EFI/BOOT/cmdline.txt` on the ESP. The stub reads that file when the firmware
passes no `root=` (firmware reset, disk moved to another computer).

Legacy BIOS (the first machine, a Gigabyte GA-880GA-UD3H with a 2011 Award
BIOS) uses a GRUB i386-pc `core.img` in the BIOS boot partition. The
embedded config loads the kernel and boots. There is no menu, no timeout,
no countdown, and no text. The stock `boot.S` "GRUB " print and the
`diskboot.S` "loading" prints are patched out. Error strings stay. The
modules in the core are `biosdisk`, `part_gpt`, `fat`, `search`,
`search_fs_file`, `linux`, `vbe`, and `boot`. `gfxpayload=1024x768x32`
selects a VESA mode before the kernel starts, so simpledrm can give
app_server `/dev/fb0` on any machine before its GPU driver loads.

The kernel file is `/bzImage` on the ESP, not `/boot` on the root. Boot
does not depend on the ext4 `ea_inode` and `^64bit` options, and growing
the root does not move the kernel. The built-in command line and the BIOS
embedded command line are the same:

```
root=PARTUUID=52454e4b-2222-4222-8222-222222222222 rw rootwait console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0
```

`amdgpu.cik_support=1 radeon.cik_support=0` is G28's line. This lane does
not enable `CONFIG_DRM_AMDGPU` and does not add amdgpu firmware. Until that
lands, the kernel prints the parameter as unknown and keeps booting.
`simpledrm` (and efifb/vesafb when the firmware framebuffer is not a simple
framebuffer) is the console. app_server starts on the best `/dev/fbN` and
can retarget when a higher-scoring node appears, including when the same
`/dev/fbN` is reused under a new name.

An early microcode cpio is `initrd /microcode.cpio` when the build produced
one. Intel blobs come from buildroot's `intel-microcode` package. AMD blobs
are concatenated only when the extracted linux-firmware tree contains
`amd-ucode/`. Late microcode loading is off. Those blobs are not on the
`CONFIG_EXTRA_FIRMWARE` line.

## First boot grow

`/usr/lib/kanso/kanso-growroot.sh` runs from `kanso-boot.sh` when
`/etc/kanso/image-kind` is `usb` or `installed`. It moves the backup GPT to
the end of the disk, grows the last partition with `sfdisk`, then
`resize2fs`. It writes `/var/lib/kanso/grow-root.done` and does not run
again. `kanso-install` does not copy that stamp, so the installed disk can
grow on its own first boot.

If the disk is smaller than the partition, it prints `disk is smaller than
the image; not shrinking`, stamps, and leaves the partition alone. A stick
smaller than the image cannot hold the image in the first place: `dd` would
stop at the end of the stick, and this path refuses to shrink. Less than
1 MiB of free space is `nothing to do`. The QEMU `-kernel` image is a
whole-disk root (`/dev/vda` with no partition node); grow skips it and does
not stamp.

## CPU

Userspace and the toolchain stay at the plain x86-64 baseline
(`BR2_x86_x86_64`, `-march=x86-64`). The kernel is `CONFIG_GENERIC_CPU`.
The Phenom II X6 1055T (K10) has SSE4a and POPCNT. It does not have SSSE3,
SSE4.1, SSE4.2, or AVX. A newer baseline made PID 1 die with SIGILL.

## Drivers built into the kernel

No modules. There is no udev. `linux-wired.fragment` turns on every
bool and tristate under `drivers/net/ethernet`, `drivers/net/phy`,
`drivers/net/mdio`, `drivers/net/pcs`, `drivers/net/usb`, `drivers/ata`,
`drivers/nvme`, `drivers/usb/host`, `drivers/usb/storage`, and
`drivers/mmc`, then turns `WLAN`, `WIRELESS`, and `CFG80211` off.
Debug, test, kunit, fault, verbose, selftest, and broken options are
left out. `olddefconfig` drops whatever the dependencies reject. That
fragment is listed after `linux.fragment`, so its `=y` wins. It does
not set the command line or the firmware list.

Regenerate it from a Linux 6.6.18 tree: collect every `config` symbol in
those Kconfig files, keep bool and tristate, drop names matching
`DEBUG|TEST|KUNIT|FAULT|VERBOSE|SELFTEST|_DBG|DEPRECATED|BROKEN`, write
`CONFIG_<name>=y`, and append the three wireless lines. Do not edit the
fragment by hand.

`linux-wifi.fragment` is merged after the display fragment, so its `=m`
wins over those three lines. Wi-Fi and Bluetooth are modules. Coldplug
loads them after the root filesystem is mounted, which is where
`/lib/firmware` lives. Do not move the blobs into `CONFIG_EXTRA_FIRMWARE`.

- Input: USB HID (already), `i8042`, `atkbd`, `psmouse`.
- Display before amdgpu: `SYSFB_SIMPLEFB`, `DRM_SIMPLEDRM`, `FB_EFI`, `FB_VESA`, plus the existing bochs and virtio-gpu DRM for QEMU. BIOS sets VESA 1024x768x32 before the kernel. Every other practical display driver is a module in `linux-display.fragment` (BUILD-013). Coldplug loads the fbdev module only when that device has no sysfs driver link. A KMS module that loaded but did not claim the card does not count.
- Sound, kernel only: `SND_HDA_INTEL`, Realtek codec, generic codec, HDMI codec.
- RTC: `RTC_DRV_CMOS`.
- `CONFIG_EXTRA_FIRMWARE` is one sorted line: the files the wired firmware packages install (`rtl_nic/` for r8169 and rtl815x, `bnx2/`, `bnx2x/`, `e100/`, `tigon/`, `intel/ice/ddp/ice.pkg`). The ice driver is built in and enters safe mode when that package is missing. G28 appends GPU firmware to that same line. This lane does not add amdgpu or radeon blobs. Wi-Fi, Bluetooth, and `regulatory.db` stay on the root filesystem (about 260 MiB). Server NIC trees (qed, netronome, mellanox) are not packed.

Kernel image size before this lane: 13108224 bytes. After the wired
drivers and NIC firmware: 21103616 bytes.

`usbutils` is not in the image. It depends on udev. BusyBox `lsusb` and
pciutils `lspci -nnk` feed `/var/log/kanso-hw.txt`.

## SSH

`KANSO_SSH_PUBKEY` (default `~/.ssh/id_ed25519.pub`) is read at build time.
`post-build.sh` copies that one file to `images/kanso-usb.pub` and still
installs every `~/.ssh/*.pub` into the QEMU rootfs. `post-image.sh` copies
`rootfs.ext4` and edits only the copy, with `debugfs`:

- `/etc/kanso/image-kind` = `usb`
- `/etc/kanso/ssh-mode` = `key-only`, or `off` when the key file is missing
- `/root/.ssh/authorized_keys` is replaced with that one key
- `/etc/shadow` root password field is set to `!`

The script reads the shadow back and refuses to continue if the field is
empty. Dropbear on the USB image is `dropbear -R -s` (password logins off).
With no key, dropbear is not started and the console says `no SSH key was
installed at build time; SSH is off`. The key is not committed.

`kanso-boot.sh` brings up the first wired NIC: the byte-order first name
under `/sys/class/net` that has a `device` link and is not wireless. It
does not hardcode `eth0`. When `net_server` is installed, that server does
DHCP and the boot script does not start a second `udhcpc`. The address is
written to the console and to `/etc/issue`. Getty is on `tty1`. `ttyS0` is
started only when the node exists.

No service row waits on a virtio or QEMU-only device.

## Installing to an internal disk

`kanso-install` is not run by boot. It requires a device argument, refuses
the boot disk, prints model, size, and partition count, and requires the
device name again (`KANSO_INSTALL_CONFIRM` or stdin). `--apply` checks
`/etc/kanso/image-kind` is `usb`, `live`, or `installed` before it writes.
A live session copies the clean system from the disc's squashfs, then the
accounts from the running session. A fake
device table (`KANSO_INSTALL_TABLE`) is for the host tests: it does not
read sysfs and it does not write. The apply path writes a new GPT with new
UUIDs, copies the root except the grow stamp, and installs both boot
paths. The ESP gets `/bzImage` and `EFI/BOOT/BOOTX64.EFI` (the same
kernel) and the microcode cpio when it exists. There is no `grub.cfg`.
The BIOS path is a new silent `core.img` (`grub-mkimage`, not
`grub-install`) whose embedded command line names the new root PARTUUID,
plus the first 440 bytes of `boot.img`. On a UEFI boot it also creates
an EFI boot entry with that command line (`efibootmgr`). The removable
UEFI path still uses the built-in USB root, so the boot entry is what
makes an installed UEFI disk find its own root. The first machine is
BIOS, and the embedded core is what that machine uses.

## Writing the stick

Do this yourself. Check the name twice. A stick smaller than the image
cannot hold it.

Before uploading either file, run the publish gate. It refuses `kanso.dev`
on a boot command line, an SSH key, a Dropbear host key, and the wrong
image-kind. An empty root password is a warning until password hashing is
in the tree, and a failure after that. Do not upload a file the gate rejects.

```
scripts/kanso-release-check.sh ~/kanso-br/images/kanso-live.iso
scripts/kanso-release-check.sh ~/kanso-br/images/kanso-usb.img
lsblk
sudo dd if=~/kanso-br/images/kanso-usb.img of=/dev/sdX bs=4M conv=fsync status=progress
```

Replace `/dev/sdX` with the stick from `lsblk`, not the internal disk.

On the PC, check:

- no bootloader text: the BIOS logo goes straight to the desktop
- the desktop on the monitor before any GPU driver loads
- keyboard and mouse
- an IP address on the console (and in `/etc/issue`)
- SSH with the key (`ssh root@<that-ip>`), and that a password is refused
- `/var/log/kanso-hw.txt`

A sample of that log taken from QEMU is labeled QEMU. It is not the PC.

## Kernel size

- before: 13108224 bytes (`bzImage` at the start of this lane)
- after: 21103616 bytes (Linux 6.6.18, every wired NIC and disk driver, NIC firmware)
