#!/bin/sh
# Build images/kanso-usb.img from the QEMU rootfs without changing it.
# The USB copy locks the root password and keeps only KANSO_SSH_PUBKEY.
# genimage and debugfs run on regular files. A block device path is refused.
set -eu

BINARIES_DIR=${1:-${BINARIES_DIR:-}}
[ -n "$BINARIES_DIR" ] || { echo "post-image: need BINARIES_DIR" >&2; exit 1; }
HOST_DIR=${HOST_DIR:-}
BUILD_DIR=${BUILD_DIR:-}
TARGET_DIR=${TARGET_DIR:-}
BASE_DIR=${BASE_DIR:-${O:-}}

refuse_block() {
	if [ -b "$1" ]; then
		echo "post-image: refusing block device $1" >&2
		exit 1
	fi
}

for p in "$BINARIES_DIR" "$BINARIES_DIR/rootfs.ext4" "$BINARIES_DIR/kanso-usb.img"; do
	refuse_block "$p"
done

BOARD=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
WORK=$BINARIES_DIR/kanso-usb-work
rm -rf "$WORK"
mkdir -p "$WORK"

# rootfs.ext4 is a symlink to rootfs.ext2. Copy the file, not the link.
SRC=$BINARIES_DIR/rootfs.ext4
[ -f "$SRC" ] || SRC=$BINARIES_DIR/rootfs.ext2
[ -f "$SRC" ] || { echo "post-image: no rootfs image" >&2; exit 1; }
refuse_block "$SRC"
USBROOT=$WORK/rootfs-usb.ext4
cp -L "$SRC" "$USBROOT"
refuse_block "$USBROOT"

DEBUGFS=$HOST_DIR/sbin/debugfs
[ -x "$DEBUGFS" ] || DEBUGFS=$HOST_DIR/usr/sbin/debugfs
[ -x "$DEBUGFS" ] || DEBUGFS=/usr/sbin/debugfs
[ -x "$DEBUGFS" ] || { echo "post-image: debugfs not found" >&2; exit 1; }

dbg() {
	# shellcheck disable=SC2086
	"$DEBUGFS" -w -R "$1" "$USBROOT"
}

dbg 'mkdir /etc/kanso' || true
dbg 'mkdir /root/.ssh' || true

# The fakeroot hook wrote image-kind=live into both images so the
# squashfs is a live system. The QEMU ext2 is not a live session.
EXTREAL=$(readlink -f "$SRC")
"$DEBUGFS" -w -R 'rm /etc/kanso/image-kind' "$EXTREAL" || true
# The fakeroot hook locked root in both images. The QEMU ext2 is the dev
# image, whose root login has an empty password (run-qemu.sh, kanso-dev.sh).
"$DEBUGFS" -R 'cat /etc/shadow' "$EXTREAL" >"$WORK/ext-shadow.in"
sed 's/^root:!:/root::/' "$WORK/ext-shadow.in" >"$WORK/ext-shadow.out"
grep -q '^root::' "$WORK/ext-shadow.out" || { echo "post-image: ext2 shadow has no root line" >&2; exit 1; }
"$DEBUGFS" -w -R 'rm /etc/shadow' "$EXTREAL"
"$DEBUGFS" -w -R "write $WORK/ext-shadow.out /etc/shadow" "$EXTREAL"
"$DEBUGFS" -w -R 'sif /etc/shadow mode 0100640' "$EXTREAL"
"$DEBUGFS" -w -R 'sif /etc/shadow uid 0' "$EXTREAL"
"$DEBUGFS" -w -R 'sif /etc/shadow gid 0' "$EXTREAL"

# The copy still has image-kind=live. debugfs write refuses an existing file.
dbg 'rm /etc/kanso/image-kind' || true
printf '%s\n' usb >"$WORK/image-kind"
dbg "write $WORK/image-kind /etc/kanso/image-kind"
dbg 'sif /etc/kanso/image-kind mode 0100644'
dbg 'sif /etc/kanso/image-kind uid 0'
dbg 'sif /etc/kanso/image-kind gid 0'

key=${KANSO_SSH_PUBKEY:-$BINARIES_DIR/kanso-usb.pub}
mode=off
if [ -n "${KANSO_SSH_PUBKEY:-}" ] && [ -f "$KANSO_SSH_PUBKEY" ]; then
	key=$KANSO_SSH_PUBKEY
fi
if [ -f "$key" ]; then
	mode=key-only
	cp "$key" "$WORK/authorized_keys"
	# One key. The QEMU image's authorized_keys is not copied forward.
	dbg 'rm /root/.ssh/authorized_keys' || true
	dbg "write $WORK/authorized_keys /root/.ssh/authorized_keys"
	dbg 'sif /root/.ssh/authorized_keys mode 0100600'
	dbg 'sif /root/.ssh/authorized_keys uid 0'
	dbg 'sif /root/.ssh/authorized_keys gid 0'
	dbg 'sif /root/.ssh mode 040700'
else
	echo "post-image: no SSH public key; the USB image will not start dropbear" >&2
	dbg 'rm /root/.ssh/authorized_keys' || true
	: >"$WORK/authorized_keys"
	dbg "write $WORK/authorized_keys /root/.ssh/authorized_keys"
fi
printf '%s\n' "$mode" >"$WORK/ssh-mode"
dbg "write $WORK/ssh-mode /etc/kanso/ssh-mode"
dbg 'sif /etc/kanso/ssh-mode mode 0100644'
dbg 'sif /etc/kanso/ssh-mode uid 0'
dbg 'sif /etc/kanso/ssh-mode gid 0'

# Lock root. The QEMU image's empty password stays on rootfs.ext4.
"$DEBUGFS" -R 'cat /etc/shadow' "$USBROOT" >"$WORK/shadow.in"
python3 - "$WORK/shadow.in" "$WORK/shadow.out" <<'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
lines = open(src).read().splitlines()
found = False
out = []
for line in lines:
    if line.startswith("root:"):
        parts = line.split(":")
        if len(parts) < 3:
            sys.exit("shadow root line is too short")
        parts[1] = "!"
        line = ":".join(parts)
        found = True
    out.append(line)
if not found:
    sys.exit("shadow has no root line")
open(dst, "w").write("\n".join(out) + "\n")
PY
dbg 'rm /etc/shadow' || true
dbg "write $WORK/shadow.out /etc/shadow"
dbg 'sif /etc/shadow mode 0100640'
dbg 'sif /etc/shadow uid 0'
dbg 'sif /etc/shadow gid 0'

"$DEBUGFS" -R 'cat /etc/shadow' "$USBROOT" >"$WORK/shadow.check"
python3 - "$WORK/shadow.check" <<'PY'
import sys
text = open(sys.argv[1]).read().splitlines()
for line in text:
    if line.startswith("root:"):
        field = line.split(":")[1]
        if field == "":
            sys.exit("root password field is empty")
        sys.exit(0)
sys.exit("shadow check found no root line")
PY

# Early microcode cpio. Intel comes from the target. AMD is copied from
# the extracted linux-firmware tree when that directory exists; buildroot
# has no amd-ucode package. Late loading stays off.
UCODE=$WORK/ucode
mkdir -p "$UCODE/kernel/x86/microcode"
intel=""
if [ -d "$TARGET_DIR/lib/firmware/intel-ucode" ]; then
	intel=$TARGET_DIR/lib/firmware/intel-ucode
elif [ -d "$BASE_DIR/target/lib/firmware/intel-ucode" ]; then
	intel=$BASE_DIR/target/lib/firmware/intel-ucode
fi
if [ -n "$intel" ] && ls "$intel"/* >/dev/null 2>&1; then
	cat "$intel"/* >"$UCODE/kernel/x86/microcode/GenuineIntel.bin"
fi
amd=$(find "$BUILD_DIR" -maxdepth 2 -type d -path '*/linux-firmware-*/amd-ucode' 2>/dev/null | head -n 1 || true)
if [ -n "$amd" ] && ls "$amd"/*.bin >/dev/null 2>&1; then
	cat "$amd"/*.bin >"$UCODE/kernel/x86/microcode/AuthenticAMD.bin"
fi
CPIO=$BINARIES_DIR/microcode.cpio
rm -f "$CPIO"
if [ -f "$UCODE/kernel/x86/microcode/GenuineIntel.bin" ] || [ -f "$UCODE/kernel/x86/microcode/AuthenticAMD.bin" ]; then
	(cd "$UCODE" && find . | cpio -o -H newc) >"$CPIO"
fi

ROOT_PARTUUID=52454e4b-2222-4222-8222-222222222222
CMDLINE="root=PARTUUID=$ROOT_PARTUUID rw rootwait console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0"
# Hidden BIOS core: no menu, no timeout, no terminal, no text. gfxpayload
# sets a VESA mode the kernel inherits as a framebuffer. UEFI does not use
# this file; the firmware loads the kernel EFI stub directly.
{
	echo "set gfxpayload=1024x768x32"
	echo "search --no-floppy --file --set=root /bzImage"
	echo "linux /bzImage $CMDLINE"
	if [ -f "$CPIO" ]; then
		echo "initrd /microcode.cpio"
	fi
	echo "boot"
} >"$WORK/embedded.cfg"
if grep -q -e menuentry -e timeout -e terminal_ "$WORK/embedded.cfg"; then
	echo "post-image: embedded GRUB config is not silent" >&2
	exit 1
fi

GRUB_MKIMAGE=$HOST_DIR/bin/grub-mkimage
[ -x "$GRUB_MKIMAGE" ] || { echo "post-image: grub-mkimage missing" >&2; exit 1; }
PC_DIR=$(find "$BUILD_DIR" -type d -path '*/grub2-*/build-i386-pc/grub-core' | head -n 1)
[ -n "$PC_DIR" ] || { echo "post-image: i386-pc grub modules missing" >&2; exit 1; }
[ -f "$PC_DIR/boot.img" ] || { echo "post-image: boot.img missing" >&2; exit 1; }

# No normal, echo, serial, or vga. Those draw a menu or text.
PC_MODS="biosdisk part_gpt fat search search_fs_file linux vbe boot"
# shellcheck disable=SC2086
"$GRUB_MKIMAGE" -d "$PC_DIR" -O i386-pc -o "$WORK/core.img" \
	-c "$WORK/embedded.cfg" -p /EFI/BOOT $PC_MODS
cp "$PC_DIR/boot.img" "$WORK/boot.img"
EMBED=$(CDPATH= cd -- "$BOARD/../../../../../scripts" && pwd)/kanso-grub-embed.sh
[ -x "$EMBED" ] || { echo "post-image: kanso-grub-embed.sh missing ($EMBED)" >&2; exit 1; }
"$EMBED" "$WORK/boot.img" "$WORK/core.img" 2048

[ -f "$BINARIES_DIR/bzImage" ] || { echo "post-image: bzImage missing" >&2; exit 1; }
cp "$BINARIES_DIR/bzImage" "$WORK/bzImage"
# UEFI: the kernel EFI stub is the removable boot file. No GRUB on this path.
cp "$BINARIES_DIR/bzImage" "$WORK/bootx64.efi"
cmp -s "$WORK/bzImage" "$WORK/bootx64.efi" || { echo "post-image: EFI stub is not the kernel" >&2; exit 1; }
refuse_block "$WORK/bzImage"

GENIMAGE=$HOST_DIR/bin/genimage
[ -x "$GENIMAGE" ] || { echo "post-image: genimage missing" >&2; exit 1; }

MICRO_FILE=""
if [ -f "$CPIO" ]; then
	cp "$CPIO" "$WORK/microcode.cpio"
	MICRO_FILE="
		file microcode.cpio {
			image = \"microcode.cpio\"
		}"
fi

cat >"$WORK/genimage.cfg" <<EOF
image kanso-esp.vfat {
	vfat {
		file EFI/BOOT/BOOTX64.EFI {
			image = "bootx64.efi"
		}
		file bzImage {
			image = "bzImage"
		}
		$MICRO_FILE
	}
	size = 120M
}

image kanso-usb.img {
	hdimage {
		partition-table-type = "gpt"
		disk-uuid = "52454e4b-3333-4333-8333-333333333333"
	}

	partition bootimg {
		in-partition-table = false
		image = "boot.img"
		offset = 0
		size = 512
		holes = {"(440; 512)"}
	}

	partition biosboot {
		partition-type-uuid = "21686148-6449-6E6F-744E-656564454649"
		partition-uuid = "52454e4b-0000-4000-8000-000000000001"
		offset = 1M
		size = 1M
		image = "core.img"
	}

	partition esp {
		partition-type-uuid = "U"
		partition-uuid = "52454e4b-1111-4111-8111-111111111111"
		offset = 2M
		size = 128M
		bootable = true
		image = "kanso-esp.vfat"
	}

	partition root {
		partition-type-uuid = "L"
		partition-uuid = "52454e4b-2222-4222-8222-222222222222"
		image = "rootfs-usb.ext4"
	}
}
EOF

rm -rf "$WORK/tmp" "$WORK/empty"
mkdir -p "$WORK/tmp" "$WORK/empty"
rm -f "$BINARIES_DIR/kanso-usb.img"
"$GENIMAGE" \
	--rootpath "$WORK/empty" \
	--tmppath "$WORK/tmp" \
	--inputpath "$WORK" \
	--outputpath "$BINARIES_DIR" \
	--config "$WORK/genimage.cfg"

refuse_block "$BINARIES_DIR/kanso-usb.img"
[ -f "$BINARIES_DIR/kanso-usb.img" ] || { echo "post-image: genimage produced no image" >&2; exit 1; }
echo "post-image: wrote $BINARIES_DIR/kanso-usb.img"

# The 2G copy is inside the disk image now. The ISO uses rootfs.squashfs,
# not this work directory.
rm -rf "$WORK"

LIVE=$BOARD/live-iso.sh
[ -x "$LIVE" ] || { echo "post-image: live-iso.sh missing ($LIVE)" >&2; exit 1; }
BINARIES_DIR="$BINARIES_DIR" HOST_DIR="$HOST_DIR" BUILD_DIR="$BUILD_DIR" \
	TARGET_DIR="$TARGET_DIR" BASE_DIR="$BASE_DIR" "$LIVE"
