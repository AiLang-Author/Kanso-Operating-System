# TEST_IMAGES — How to test Kanso images before release

One QEMU script tests both images in every boot mode. The release gate
catches security and structure problems. The smoke test checks every GUI
app.

## Step 1: Release gate

```sh
scripts/kanso-release-check.sh ~/kanso-br/images/kanso-usb.img
scripts/kanso-release-check.sh ~/kanso-br/images/kanso-live.iso
```

The gate checks:
- No SSH private keys or host keys in the image.
- No files owned by a non-system uid outside /home, /tmp, /users.
- Root password is locked (USB) or empty (QEMU only).
- EFI system partition exists and contains BOOTX64.EFI.
- GRUB config has no menu, timeout, or terminal (silent boot).
- Squashfs (ISO) has no non-root files outside expected paths.
- Volume label matches os-release VERSION_ID.

**A release that fails the gate does not ship.**

Pass is exit 0 with no PROBLEM lines. Warnings are acceptable.

## Step 2: QEMU boot matrix

Use `run-qemu.sh` to test all boot paths from one script. Every test
must reach `[INIT] login screen` on serial within 60 seconds.

### USB image — four modes

```sh
BOARD=config/buildroot/board/kanso/qemu-x86_64

# BIOS, USB bus (the default real-hardware path)
$BOARD/run-qemu.sh --pc --firmware bios --bus usb \
  --serial-log /tmp/usb-bios-usb.log --port 2280

# BIOS, AHCI (SATA disk)
$BOARD/run-qemu.sh --pc --firmware bios --bus ahci \
  --serial-log /tmp/usb-bios-ahci.log --port 2281

# UEFI, USB bus
$BOARD/run-qemu.sh --pc --firmware uefi --bus usb \
  --serial-log /tmp/usb-uefi-usb.log --port 2282

# UEFI, NVMe
$BOARD/run-qemu.sh --pc --firmware uefi --bus nvme \
  --serial-log /tmp/usb-uefi-nvme.log --port 2283
```

### Live ISO — four modes

```sh
IMAGES=~/kanso-br/images
ISO=$IMAGES/kanso-live.iso

# BIOS CD-ROM
qemu-system-x86_64 -enable-kvm -cpu host -m 2G -smp 2 \
  -cdrom "$ISO" -display none -serial stdio

# BIOS raw disk (USB stick written with dd)
qemu-system-x86_64 -enable-kvm -cpu host -m 2G -smp 2 \
  -drive file="$ISO",format=raw,if=virtio,snapshot=on \
  -display none -serial stdio

# UEFI CD-ROM
qemu-system-x86_64 -enable-kvm -cpu host -m 2G -smp 2 \
  -machine q35 \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file=/tmp/test-vars.fd \
  -cdrom "$ISO" -display none -serial stdio

# UEFI raw disk
qemu-system-x86_64 -enable-kvm -cpu host -m 2G -smp 2 \
  -machine q35 \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file=/tmp/test-vars.fd \
  -drive file="$ISO",format=raw,if=virtio,snapshot=on \
  -display none -serial stdio
```

Copy `OVMF_VARS_4M.fd` to `/tmp/test-vars.fd` before each UEFI test.

### Pass criteria

Each boot must show on serial output:
1. `[INIT]` lines (PID 1 started).
2. `[SCHEMA]` lines (database bootstrapped, accounts seeded).
3. `[INIT] login screen` or `[INIT] login accepted admin` (live ISO
   auto-logs in).
4. `start Tracker` / `start Deskbar` (desktop is up).
5. No kernel panic, no segfault in Init.

## Step 3: Smoke test (apps)

With the QEMU dev image running (desktop up, SSH on port 2223):

```sh
scripts/kanso-app-smoke.sh --port 2223 --out /tmp/smoke
```

This launches every GUI app in `/usr/bin` that starts with an uppercase
letter, waits 6 seconds, and checks if it has a window and is still
running. Results: OK / NOWIN / EXIT / CRASH per app, plus a screenshot.

For the USB or ISO image (SSH may be off), use `--pc` with `--port` and
watch the display window manually, or use the monitor socket for
screendumps.

## Step 4: Manual checks

After the boot matrix passes, verify by hand in a headed QEMU:

1. **Login screen** (USB image): type `admin` / `password`, sign in.
2. **Desktop**: Deskbar with Start button, Tracker showing `/`.
3. **Terminal**: opens, shell works, `uname -a` prints.
4. **Network**: `ping -c1 kansoos.com` or `wget -q -O- https://kansoos.com`.
5. **App Store**: opens and shows the catalog.
6. **Media**: play a video or audio file (if available).
7. **Installer** (ISO only): opens, shows available disks.

## The single test command (future)

Today the matrix is run manually. The goal is a single script:

```sh
scripts/kanso-test-images.sh ~/kanso-br/images
```

that runs the gate, boots all 8 QEMU modes (4 USB + 4 ISO) in parallel
with `--headless`, waits for each to reach the login screen (serial
match), runs the smoke test on the dev image, and reports pass/fail per
mode. This does not exist yet.

## Files

| Path | Purpose |
|------|---------|
| `scripts/kanso-release-check.sh` | Wrapper; calls the Python gate |
| `scripts/kanso-release-check.py` | Release gate: structure, security, layout checks |
| `scripts/kanso-app-smoke.sh` | Per-app launch/window/crash check |
| `config/buildroot/board/kanso/qemu-x86_64/run-qemu.sh` | QEMU launcher (dev and --pc modes) |
