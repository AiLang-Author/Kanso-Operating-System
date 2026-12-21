#!/bin/sh
# Pack images/kanso-live.iso from the finished rootfs.squashfs.
# Called by post-image.sh. Does not run mksquashfs on target/.
set -eu

BINARIES_DIR=${BINARIES_DIR:-}
HOST_DIR=${HOST_DIR:-}
BUILD_DIR=${BUILD_DIR:-}
TARGET_DIR=${TARGET_DIR:-}
[ -n "$BINARIES_DIR" ] || { echo "live-iso: need BINARIES_DIR" >&2; exit 1; }
[ -n "$BUILD_DIR" ] || { echo "live-iso: need BUILD_DIR" >&2; exit 1; }
[ -n "$TARGET_DIR" ] || { echo "live-iso: need TARGET_DIR" >&2; exit 1; }

tool() {
	name=$1
	if [ -n "$HOST_DIR" ] && [ -x "$HOST_DIR/bin/$name" ]; then
		echo "$HOST_DIR/bin/$name"
		return
	fi
	if [ -n "$HOST_DIR" ] && [ -x "$HOST_DIR/sbin/$name" ]; then
		echo "$HOST_DIR/sbin/$name"
		return
	fi
	command -v "$name" 2>/dev/null || true
}

XORRISO=$(tool xorriso)
MCOPY=$(tool mcopy)
MMD=$(tool mmd)
MKFS_VFAT=$(tool mkfs.vfat)
[ -n "$XORRISO" ] && [ -x "$XORRISO" ] || { echo "live-iso: xorriso missing" >&2; exit 1; }
[ -n "$MCOPY" ] && [ -x "$MCOPY" ] || { echo "live-iso: mcopy missing" >&2; exit 1; }
[ -n "$MMD" ] && [ -x "$MMD" ] || { echo "live-iso: mmd missing" >&2; exit 1; }
[ -n "$MKFS_VFAT" ] && [ -x "$MKFS_VFAT" ] || { echo "live-iso: mkfs.vfat missing" >&2; exit 1; }

SQ=$BINARIES_DIR/rootfs.squashfs
[ -f "$SQ" ] || { echo "live-iso: rootfs.squashfs missing" >&2; exit 1; }
[ -f "$BINARIES_DIR/bzImage" ] || { echo "live-iso: bzImage missing" >&2; exit 1; }

OSREL=$TARGET_DIR/usr/lib/os-release
[ -f "$OSREL" ] || OSREL=$TARGET_DIR/etc/os-release
VER=$(sed -n 's/^VERSION_ID=//p' "$OSREL" | head -n 1)
VER=${VER#\"}
VER=${VER%\"}
[ -n "$VER" ] || { echo "live-iso: VERSION_ID missing" >&2; exit 1; }
LABEL=KANSO_$VER
case $LABEL in
	*[!A-Za-z0-9._-]*)
		echo "live-iso: bad volume label $LABEL" >&2
		exit 1
		;;
esac

LINUX=""
for d in "$BUILD_DIR"/linux-*; do
	case $d in
		*linux-firmware*) continue ;;
	esac
	[ -f "$d/vmlinux" ] || continue
	LINUX=$d
	break
done
[ -n "$LINUX" ] || { echo "live-iso: kernel tree missing" >&2; exit 1; }

BOARD=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$BOARD/../../../../.." && pwd)
INIT_C=$ROOT/src/kanso/live/init.c
KERN_PY=$ROOT/scripts/kanso-live-kernel.py
[ -f "$INIT_C" ] || { echo "live-iso: init.c missing" >&2; exit 1; }
[ -f "$KERN_PY" ] || { echo "live-iso: kanso-live-kernel.py missing" >&2; exit 1; }

WORK=$BINARIES_DIR/kanso-live-work
rm -rf "$WORK"
mkdir -p "$WORK/iso/boot/grub" "$WORK/iso/live" "$WORK/initrd"

gcc -static -Os -s -Wall -Wextra -o "$WORK/initrd/init" "$INIT_C" -D"KANSO_LABEL=\"$LABEL\""
chmod 755 "$WORK/initrd/init"

# newc member name is "init", which the kernel runs as /init.
(cd "$WORK/initrd" && echo init | cpio -o -H newc) >"$WORK/init.cpio"

CPIO=$BINARIES_DIR/microcode.cpio
if [ -f "$CPIO" ]; then
	cat "$CPIO" "$WORK/init.cpio" >"$WORK/iso/live/initrd"
else
	cp "$WORK/init.cpio" "$WORK/iso/live/initrd"
fi

# Original USB command line, for the installed disk. The live kernel is
# the one GRUB and the EFI stub boot.
cp "$BINARIES_DIR/bzImage" "$WORK/iso/live/bzImage"
python3 "$KERN_PY" "$LINUX" "$WORK/iso/live/vmlinuz" "$BINARIES_DIR/bzImage"

if [ -f "$CPIO" ]; then
	cp "$CPIO" "$WORK/iso/live/microcode.cpio"
fi

# Hardlink: the squashfs is already compressed and must not be rebuilt.
ln "$SQ" "$WORK/iso/live/root.squashfs"

CMDLINE="kanso.live console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0"
{
	echo "set gfxpayload=1024x768x32"
	echo "search --no-floppy --file --set=root /live/root.squashfs"
	echo "linux /live/vmlinuz $CMDLINE"
	echo "initrd /live/initrd"
	echo "boot"
} >"$WORK/grub.cfg"
if grep -q -e menuentry -e timeout -e terminal_ "$WORK/grub.cfg"; then
	echo "live-iso: GRUB config is not silent" >&2
	exit 1
fi
cp "$WORK/grub.cfg" "$WORK/iso/boot/grub/grub.cfg"

PC_DIR=$(find "$BUILD_DIR" -type d -path '*/grub2-*/build-i386-pc/grub-core' | head -n 1)
[ -n "$PC_DIR" ] || { echo "live-iso: i386-pc grub modules missing" >&2; exit 1; }
[ -f "$PC_DIR/cdboot.img" ] || { echo "live-iso: cdboot.img missing" >&2; exit 1; }
[ -f "$PC_DIR/boot_hybrid.img" ] || { echo "live-iso: boot_hybrid.img missing" >&2; exit 1; }
GRUB_MKIMAGE=$HOST_DIR/bin/grub-mkimage
[ -x "$GRUB_MKIMAGE" ] || { echo "live-iso: grub-mkimage missing" >&2; exit 1; }

# iso9660 reads the disc. The embedded config boots immediately.
PC_MODS="biosdisk iso9660 part_gpt part_msdos search search_fs_file linux vbe boot"
# shellcheck disable=SC2086
"$GRUB_MKIMAGE" -d "$PC_DIR" -O i386-pc -o "$WORK/core.img" \
	-c "$WORK/grub.cfg" -p /boot/grub $PC_MODS
cat "$PC_DIR/cdboot.img" "$WORK/core.img" >"$WORK/iso/boot/grub/grub-eltorito.img"

# EFI system partition: the live kernel and the one initrd. Sized to the
# files, not a fixed 120M, so the ISO stays small.
EFI_DIR=$WORK/efi-files
mkdir -p "$EFI_DIR/EFI/BOOT"
cp "$WORK/iso/live/vmlinuz" "$EFI_DIR/EFI/BOOT/BOOTX64.EFI"
cp "$WORK/iso/live/initrd" "$EFI_DIR/EFI/BOOT/initrd"
bytes=$(du -sb "$EFI_DIR" | awk '{print $1}')
kb=$(( (bytes / 1024) + 4096 ))
"$MKFS_VFAT" -C "$WORK/iso/boot/efi.img" "$kb" >/dev/null
export MTOOLS_SKIP_CHECK=1
"$MMD" -i "$WORK/iso/boot/efi.img" ::/EFI ::/EFI/BOOT
"$MCOPY" -i "$WORK/iso/boot/efi.img" "$EFI_DIR/EFI/BOOT/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI
"$MCOPY" -i "$WORK/iso/boot/efi.img" "$EFI_DIR/EFI/BOOT/initrd" ::/EFI/BOOT/initrd

OUT=$BINARIES_DIR/kanso-live.iso
rm -f "$OUT"
# Written to a USB stick, the ISO is a disk with a plain MBR: partition 1
# is the ISO, marked bootable for BIOSes that want an active partition,
# and partition 2 is the EFI system partition. GRUB's boot_hybrid.img
# needs --grub2-mbr and --grub2-boot-info; -isohybrid-mbr is for
# isolinux's MBR and left the stick unbootable on a BIOS. The UEFI El
# Torito entry points at the same partition, so a disc and a stick boot
# the same EFI image.
mv "$WORK/iso/boot/efi.img" "$WORK/efi.img"
"$XORRISO" -as mkisofs \
	-V "$LABEL" \
	-J -R \
	-b boot/grub/grub-eltorito.img \
	-no-emul-boot \
	-boot-load-size 4 \
	-boot-info-table \
	--grub2-boot-info \
	--grub2-mbr "$PC_DIR/boot_hybrid.img" \
	--mbr-force-bootable \
	-partition_offset 16 \
	-append_partition 2 0xef "$WORK/efi.img" \
	-eltorito-alt-boot \
	-e --interval:appended_partition_2:all:: \
	-no-emul-boot \
	-o "$OUT" \
	"$WORK/iso"

python3 - "$OUT" "$LABEL" <<'PY'
import sys
path, label = sys.argv[1], sys.argv[2]
data = open(path, "rb").read(32768 + 64)
desc = data[32768:32768 + 64]
if desc[0:1] != b"\x01" or desc[1:6] != b"CD001":
    sys.exit("live-iso: primary volume descriptor missing")
got = desc[40:72].decode("ascii", "replace").rstrip(" ")
if got != label:
    sys.exit("live-iso: volume label is %r, wanted %s" % (got, label))
PY

size=$(stat -c %s "$OUT")
echo "live-iso: wrote $OUT ($size bytes, label $LABEL)"
rm -rf "$WORK"
