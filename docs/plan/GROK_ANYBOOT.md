# Grok brief: the anyboot image (CD, DVD, USB, QEMU; BIOS and UEFI)

Alpha1 item 7 (`ALPHA1_CHECKLIST.md`): one published file that boots from optical media or USB, on legacy BIOS and on UEFI. Issue #4 asked for an ISO for QEMU and CD-R. Today the release is `kanso-usb.img`, a writable GPT disk. A CD is read-only, so this needs a live mode, not just a different container.

Build on the dev host (`~/buildroot`, output `~/kanso-br`). About 20 GB free there; delete scratch trees when done.

## What exists

- `board/kanso/pc-x86_64/post-image.sh` writes `kanso-usb.img`. Partition 1 is the BIOS GRUB core (a hidden i386-pc core from `grub-mkimage` plus `scripts/kanso-grub-embed.sh`), partition 2 is the ESP (`EFI/BOOT/BOOTX64.EFI` is the kernel's EFI stub; there is no UEFI GRUB), partition 3 is the ext4 root. The command line is `root=PARTUUID=52454e4b-… rw rootwait console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0`.
- There is no initramfs. AOS Init is PID 1 straight on the ext4 root.
- `scripts/kanso-boot.sh` runs the Installer helper and `kanso-growroot.sh` when `/etc/kanso/image-kind` is `usb` or `installed`.
- The Installer already says "Copy this live system onto another disk".
- Buildroot already builds `images/grub-eltorito.img` (GRUB's El Torito BIOS image).
- Kernel: `ISO9660_FS`, `JOLIET`, `BLK_DEV_SR`, `BLK_DEV_LOOP`, `OVERLAY_FS`, `BLK_DEV_INITRD` are on. `SQUASHFS` is off.
- Buildroot 2024.02 has `host-xorriso` and `host-squashfs`.

## The image: `kanso-live.iso`

One hybrid ISO 9660 file, made with `xorriso -as mkisofs`:
- **BIOS from CD:** El Torito boot with `grub-eltorito.img` and a small `grub.cfg`.
- **UEFI from CD:** an El Torito EFI entry pointing at a FAT image holding `EFI/BOOT/BOOTX64.EFI`, the kernel EFI stub, with the live command line built in. Same no-menu, no-text boot as today.
- **USB and QEMU disk:** isohybrid MBR plus GPT (`-isohybrid-mbr`, `-isohybrid-gpt-basdat`, the EFI image appended as a partition), so `dd` to a stick and `-drive file=kanso-live.iso` both boot.
- **Root:** the target tree as `live/root.squashfs` (zstd). Turn on `CONFIG_SQUASHFS` and `CONFIG_SQUASHFS_ZSTD` in `linux.fragment`.
- **initramfs:** `live/initrd`, see below.
- Volume label: `KANSO_<version>`, the same string the initramfs looks for.

`post-image.sh` writes the ISO next to `kanso-usb.img`. Both are built; the owner decides later whether the `.img` keeps being published.

## The live boot

A small initramfs `/init`, written in C, statically linked, no shell, no busybox:
1. Mount `/proc`, `/sys`, `/dev` (devtmpfs).
2. Wait (up to 15 s, polling) for a block device whose ISO 9660 volume label is the image's label. Check `sr*`, then `sd*`, `nvme*`, `vd*`, including the partitions of a USB stick the ISO was written to. Read the label from the primary volume descriptor at offset 32768; do not trust device names.
3. Mount it read-only at `/run/live/medium`. Loop-mount `live/root.squashfs` read-only at `/run/live/lower`.
4. Mount a tmpfs at `/run/live/rw` (size: half of RAM), and `upper` and `work` under it.
5. Mount overlay `lowerdir=/run/live/lower,upperdir=…/upper,workdir=…/work` at `/newroot`.
6. Move `/run/live` into the new root (`MS_MOVE`), switch root (`MS_MOVE` the new root onto `/`, `chroot`, `chdir`), then `execve("/sbin/init")`. Free the initramfs files first.
7. On any failure, print the step and the errno on the console and stay up; never reboot in a loop.

Kernel command line on the ISO: `kanso.live console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0`. No `root=`.

## Init and the services in live mode

`/etc/kanso/image-kind` is `live` in the squashfs, written by post-image, not by hand.
- `kanso-boot.sh`: `live` runs the Installer helper and does **not** run growroot.
- Init, PostgreSQL, FileTree, and `/data` work unchanged on the overlay: their writes land in RAM. Check the cluster's first start, setup, and sign-in all work on overlay (no `O_DIRECT`, no fs features overlay lacks).
- The sign-in screen says once, in the status line: "Live session: changes are lost at shutdown. Use the Installer to install Kanso."
- **Installer in live mode:** copy the root from `/run/live/lower` (the pristine squashfs), not from `/`, then copy the accounts the way it does today. The installed disk gets `image-kind installed`, a `root=PARTUUID` command line, and the normal writable boot, the same as installing from the USB image today.
- Minimum RAM for the live session: measure it and put the number in the release notes.

## The publish gate (Alpha1 item 7, second half)

`scripts/kanso-release-check.sh <image>` fails when any of these is true, for both `.iso` and `.img`:
- `kanso.dev` on any boot command line in the image (GRUB configs, the EFI stub's built-in command line).
- `/root/.ssh/authorized_keys` is non-empty, or `/etc/dropbear` has host keys.
- root's password in `/etc/shadow` is empty. (Coordinate with `GROK_ROOT_PASSWORD.md`; until that lands, the gate prints a warning, and the owner decides.)
- `image-kind` is not `usb` (for `.img`) or `live` (for `.iso`).

The release steps in the docs run the gate before upload.

## Check

- **QEMU, BIOS, as a CD:** `-cdrom kanso-live.iso`. It boots to sign-in, sign-in works, and the desktop is up.
- **QEMU, UEFI, as a CD:** the same with OVMF.
- **QEMU, as a disk:** `-drive file=kanso-live.iso,format=raw`, both firmwares, to stand in for the ISO written to a USB stick.
- **Live mode:** typing at sign-in with a PS/2 decoy plus a USB keyboard works (the c96bc64 fix). A file saved in Documents is there until shutdown and gone after.
- **Installer from the live session:** install onto a second blank virtual disk, remove the ISO, and boot the disk. It comes up writable with `image-kind installed`, and the account made in the live session is there.
- `kanso-release-check.sh` passes on a keyless build and fails on a dev build.
- Report the ISO size, the boot time to sign-in from CD in QEMU, and the live session's RAM use after sign-in.
- Real hardware, if the owner has a burner: one CD-R boot on the PC.

Commit in small steps on main and push. Do not publish a release; the owner does that.

## Update 2026-12-20: priority, and what changed since the brief

- **Priority.** The ISO is required, not optional, and comes next after the
  current lanes. The live session only has to be good enough to install
  Kanso: it boots to sign-in, and the OS Installer is on the desktop (the
  `os_installer.sh` first-login script already puts it there). Nothing beyond
  that is in scope for this lane: no saved live data, no persistence
  partition, no boot menu.
- **Build the squashfs with Buildroot's own rootfs step**
  (`BR2_TARGET_ROOTFS_SQUASHFS=y`, zstd), not with `mksquashfs` run on
  `target/` in post-image.
  - Running `mksquashfs` on `target/` as the build user gives every file
    uid 1000 in the image. uid 1000 is the guest's `admin` account. kanso-jaild
    then refuses every jailed app, and the App Store does not start: that
    happened in the dev VM on 2026-12-19.
  - Buildroot's rootfs step runs inside fakeroot, applies the permission
    tables, and runs the post-fakeroot scripts, including
    `check-system-owner.sh` (4db5696). That script stops the build when a
    system file is not root's.
  - The ISO's post-image step only packs the finished `rootfs.squashfs` into
    the ISO.
- **The image reports Kanso OS 2026.4** in `/etc/os-release` (00b51c2). The
  App Store sends that version to kansoos.com. The squashfs inherits the
  file from `post-build.sh`, so do not overwrite it.
- **Checks to add:**
  - In the live session from `-cdrom`: the App Store opens and lists the 141
    packages.
  - Run `find / -xdev -uid 1000` outside `/users`, `/data` and `/home`: it
    prints nothing.
