# Scripts

Which script to use, and when. Every script's own header has the details.

## The three ways to build

| You want | Run | Output | Ships? |
|----------|-----|--------|--------|
| An image to test for a release, or to publish | `scripts/kanso-release.sh <name>` | `~/kanso-release/<name>/` | Yes |
| To try a code change in a running guest, in seconds | `scripts/kanso-dev.sh` | pushed into the guest | Never |
| A fresh local image with your SSH key | `scripts/kanso-buildroot.sh` | `~/kanso-br/images/` | Never |

Rules:

- **Anything you test for a release, or publish, comes from
  `kanso-release.sh`.** It builds the pushed HEAD in a clean worktree, never
  the working tree. It puts no SSH key in the image, writes the commit into
  `/etc/os-release` as `BUILD_ID`, and refuses to finish unless the image
  carries that ID and passes `kanso-release-check.sh`. Steps:
  `RELEASE_POLICY.md`.
- **Check what you are testing:** `cat /etc/os-release`. `BUILD_ID=dev` is a
  dev build. A commit hash is a release build from that commit.
- `kanso-buildroot.sh` with no arguments rebuilds Kanso from the checkout,
  then the image. It uses the working tree (uncommitted work included) and
  your SSH key. Use it when the base system changes (packages, kernel,
  defconfig, overlay, fonts), or for a clean local image.
- `kanso-dev.sh` builds into `build-guest/` and pushes only the files that
  changed. `/sbin/init` changes need a guest reboot. A push checks the
  guest's free space first and copies nothing if it doesn't fit.
- Don't publish a `~/kanso-br/images/` file. It has your SSH key and
  `BUILD_ID=dev`.

## QEMU

- `config/buildroot/board/kanso/qemu-x86_64/run-qemu.sh` boots
  `~/kanso-br/images/rootfs.ext4` (or `--rootfs FILE`) as an installed
  system, in dev mode (`kanso.dev`). It grows the disk to 8G before boot
  (`KANSO_QEMU_DISK=12G` for more). SSH: `ssh -p 2223 root@127.0.0.1`.
- That boot skips the live session, so the Installer and DriveSetup don't
  start on their own. To test first start, boot a USB image the way a PC
  does: put `kanso-usb.img` in a folder (for a release,
  `xz -dc <name>-usb.img.xz`) and run
  `run-qemu.sh --pc --firmware uefi --bus usb <folder>`. `--pc` has no
  window (serial, SSH on 2272, monitor socket), so it suits scripted checks.
  To look at the desktop, run QEMU with the same disk and a window:
  ```
  cp /usr/share/OVMF/OVMF_VARS_4M.fd vars.fd
  qemu-system-x86_64 -enable-kvm -cpu host -m 4G -smp 2 \
    -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
    -drive if=pflash,format=raw,file=vars.fd \
    -device qemu-xhci,id=xhci -drive if=none,id=disk,format=raw,file=kanso-usb.img \
    -device usb-storage,bus=xhci.0,drive=disk -device usb-tablet,bus=xhci.0 \
    -device VGA,vgamem_mb=32 -display gtk \
    -netdev user,id=n0 -device e1000e,netdev=n0
  ```
- Real hardware: the hardware database at https://kansoos.com/hardware
  lists PCs and peripherals and how they work. Anyone can search it; adding
  takes a free account. Add each machine you test.
- One QEMU window at a time. Check `pgrep -af qemu-system` before starting
  one. Other agents' VMs use other SSH ports; leave them alone.

## Host scripts

Images and release:

| Script | Job |
|--------|-----|
| `kanso-release.sh` | Release image: clean worktree, checks, ISO + USB + SHA256SUMS |
| `kanso-release-check.sh` / `.py` | Refuses an image that carries `kanso.dev`, an SSH key, a Dropbear host key, or a bad root password |
| `kanso-buildroot.sh` | Lean image in `~/kanso-br`. `usb` builds the USB image and the ISO |
| `kanso-buildroot-dev.sh` | Developer image (compiler included, 8G) in `~/kanso-br-dev` |
| `kanso-live-kernel.py` | Called by the ISO build: kernel with the live command line |
| `kanso-grub-embed.sh` | Called by the image and install steps: BIOS GRUB at a fixed LBA |

Dev loop and tests:

| Script | Job |
|--------|-----|
| `kanso-dev.sh` | Build, push changed files to a guest (`--host` for the PC), restart |
| `kanso-stage.sh` | Guest file layout, shared by `kanso-dev.sh` and `kanso.mk` |
| `kanso-app-smoke.sh` | Launch GUI apps in a guest; OK / NOWIN / EXIT / CRASH |
| `kanso-hw-qemu.sh` | Automated: boots `kanso-usb.img` six ways (UEFI/BIOS on USB, AHCI, NVMe) |
| `kanso-boot-video.sh` | Record a boot to video |
| `filetree-bench.sh` | FileTree speed and leak check (piped into a guest) |

Packages (KPac):

| Script | Job |
|--------|-----|
| `kpac-port.sh` | Build one Kanso-Ports recipe into an unsigned .kpac. A GUI port sets `section=` |
| `kpac-pack-lib.py` | Pack the shared libraries as kind-lib packages |
| `kpac-deps.sh` | Dependency generator every .kpac producer calls |
| `kpac-deps-check.sh` / `kpac-needed-check.sh` | Check a package set's dependencies and DT_NEEDED |
| `kpac-publish.sh` | Publish **signed** packages. Only the owner signs; only after the owner reads the report |

Code checks:

| Script | Job |
|--------|-----|
| `check_init_syscalls.sh` | Init's syscall numbers match x86-64 |
| `compile_check.sh` | Build the kit static libraries |
| `link_probe.sh` + `link_lanes.tsv` | Undefined symbols per lane. Never raise `docs/plan/link_baseline.txt` |
| `shim_audit.sh` | Unregistered compatibility shims (must be 0) |
| `symbol_versions.sh` | Kanso symbol-version linker script |

## Guest scripts

Installed into the image. Don't run them on the host.

`kanso-boot.sh`, `kanso-bootattrs.sh`, `kanso-deskbar-links.sh` (also run by
`kanso-stage.sh`), `kanso-first-login.sh`, `kanso-first-nic.sh`,
`kanso-growroot.sh`, `kanso-home-setup.sh`, `kanso-hwreport.sh`,
`kanso-install.sh`, `kanso-showip.sh`, `kanso-wifi-sim.sh`, `kanso-jobs`,
`kpac-activate-helper`.

## Known gaps

- `kanso-release-check.sh --self-test` fails its three "reader matches
  debugfs" cases (each reads 0 bytes). The image checks themselves pass
  and refuse correctly.
