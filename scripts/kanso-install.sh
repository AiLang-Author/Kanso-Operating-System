#!/bin/sh
# Copy the running Kanso system onto a disk the user names.
# Never run this on the host. The default is --check, which does not write.
# --apply writes only when /etc/kanso/image-kind is usb, live, or installed,
# and that check happens before any device is written. A fake device table
# (KANSO_INSTALL_TABLE) never reads host sysfs and never writes.
#
# The OS Installer window calls --list, then --apply. --list prints
# whole disks except the boot disk and does not write.
#
# Boot is not configured by hand. UEFI loads the kernel EFI stub
# (EFI/BOOT/BOOTX64.EFI is bzImage). There is no GRUB on that path.
# The EFI boot entry carries the new root, so the built-in USB command
# line is not the one that wins. BIOS uses one silent GRUB core in the
# BIOS boot partition: no menu, no timeout, no terminal, no grub.cfg.
#
# Exit codes:
#   0  check passed, or apply finished
#   2  no device argument
#   3  target is the boot disk
#   4  unknown device (only when a table is set, or the node is missing)
#   5  confirmation does not match the device
#   6  apply refused (not a Kanso image, or table mode)
#   7  usage
set -u

ROOT=${KANSO_INSTALL_ROOT:-}
TABLE=${KANSO_INSTALL_TABLE:-}
CONFIRM=${KANSO_INSTALL_CONFIRM:-}

usage() {
	echo "usage: kanso-install [--check|--apply] DEVICE" >&2
	echo "       kanso-install --list" >&2
	echo "       kanso-install --bios-config PARTUUID" >&2
	exit 7
}

# BIOS only. The same text is embedded in core.img. Nothing on disk is a
# GRUB config a person edits.
bios_config() {
	uuid=$1
	initrd=$2
	{
		echo "set gfxpayload=1024x768x32"
		echo "search --no-floppy --file --set=root /bzImage"
		echo "linux /bzImage root=PARTUUID=$uuid rw rootwait console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0"
		if [ "$initrd" = yes ]; then
			echo "initrd /microcode.cpio"
		fi
		echo "boot"
	}
}

assert_silent() {
	if grep -q -e menuentry -e timeout -e terminal_ "$1"; then
		echo "kanso-install: BIOS config is not silent" >&2
		exit 1
	fi
}

# Whole-disk name for a /dev node or a findmnt source (sda, nvme0n1, sr0).
disk_of() {
	base=$(basename "$1")
	[ -n "$base" ] || return 0
	if [ -f "/sys/class/block/$base/partition" ]; then
		base=$(basename "$(dirname "$(readlink -f "/sys/class/block/$base")")")
	fi
	printf '%s\n' "$base"
}

# The running root, and the live disc when this session booted from the ISO.
# Cached. A pipe would hide the result in a subshell.
SKIP_DISKS=""
load_skip_disks() {
	src=""
	base=""
	[ -n "$SKIP_DISKS" ] && return 0
	SKIP_DISKS=" "
	src=$(findmnt -n -o SOURCE / 2>/dev/null || awk '$2=="/"{print $1; exit}' /proc/mounts)
	if [ -n "$src" ]; then
		base=$(disk_of "$src")
		[ -n "$base" ] && SKIP_DISKS="$SKIP_DISKS$base "
	fi
	if [ -d /run/live/medium ]; then
		src=$(findmnt -n -o SOURCE /run/live/medium 2>/dev/null || awk '$2=="/run/live/medium"{print $1; exit}' /proc/mounts)
		if [ -n "$src" ]; then
			base=$(disk_of "$src")
			[ -n "$base" ] && SKIP_DISKS="$SKIP_DISKS$base "
		fi
	fi
}

disk_skipped() {
	load_skip_disks
	case $SKIP_DISKS in
		*" $1 "*) return 0 ;;
	esac
	return 1
}

mode=check
dev=""
while [ $# -gt 0 ]; do
	case $1 in
		--check) mode=check ;;
		--apply) mode=apply ;;
		--list) mode=list ;;
		--bios-config) mode=bios-config ;;
		-h|--help) usage ;;
		--*) echo "kanso-install: unknown option $1" >&2; exit 7 ;;
		*)
			if [ -n "$dev" ]; then
				echo "kanso-install: one device only" >&2
				exit 7
			fi
			dev=$1
			;;
	esac
	shift
done

if [ "$mode" = bios-config ]; then
	case $dev in
		[0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]-[0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]-[0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]-[0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]-[0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F][0-9a-fA-F]) ;;
		*)
			echo "kanso-install: --bios-config needs a PARTUUID" >&2
			exit 7
			;;
	esac
	cfg=$(mktemp)
	bios_config "$dev" no >"$cfg"
	assert_silent "$cfg"
	cat "$cfg"
	rm -f "$cfg"
	exit 0
fi

# One disk per line: path, model, size. The boot disk is left out.
# The OS Installer window reads this. Nothing is written.
if [ "$mode" = list ]; then
	if [ -n "$dev" ]; then
		echo "kanso-install: --list takes no device" >&2
		exit 7
	fi
	if [ -n "$TABLE" ]; then
		while IFS= read -r line || [ -n "$line" ]; do
			[ -n "$line" ] || continue
			case $line in \#*) continue ;; esac
			tboot=$(printf '%s' "$line" | cut -d'|' -f5)
			[ "$tboot" = 1 ] && continue
			tpath=$(printf '%s' "$line" | cut -d'|' -f1)
			tmodel=$(printf '%s' "$line" | cut -d'|' -f2)
			tsize=$(printf '%s' "$line" | cut -d'|' -f3)
			printf '%s\t%s\t%s\n' "$tpath" "$tmodel" "$tsize"
		done <"$TABLE"
		exit 0
	fi
	for sys in /sys/class/block/*; do
		[ -d "$sys" ] || continue
		[ -f "$sys/partition" ] && continue
		[ -e "$sys/device" ] || continue
		base=$(basename "$sys")
		case $base in
			*[!A-Za-z0-9_-]*) continue ;;
			loop*) continue ;;
		esac
		disk_skipped "$base" && continue
		model=$(cat "$sys/device/model" 2>/dev/null || echo unknown)
		model=$(printf '%s' "$model" | tr '\n\t' '  ')
		sectors=$(cat "$sys/size" 2>/dev/null || echo 0)
		printf '%s\t%s\t%s\n' "/dev/$base" "$model" "${sectors} sectors"
	done
	exit 0
fi

if [ -z "$dev" ]; then
	echo "kanso-install: no device" >&2
	exit 2
fi

# Apply is refused before any write, including on the host.
if [ "$mode" = "apply" ]; then
	kind=""
	if [ -f "$ROOT/etc/kanso/image-kind" ]; then
		kind=$(cat "$ROOT/etc/kanso/image-kind" 2>/dev/null || true)
	fi
	if [ "$kind" != "usb" ] && [ "$kind" != "live" ] && [ "$kind" != "installed" ]; then
		echo "kanso-install: refusing to write; image-kind is '${kind:-unset}'" >&2
		exit 6
	fi
	if [ -n "$TABLE" ]; then
		echo "kanso-install: refusing to write in table mode" >&2
		exit 6
	fi
fi

model=""
size=""
parts=""
boot=0
found=0

if [ -n "$TABLE" ]; then
	# path|model|size|partitions|boot   boot is 1 or 0.
	while IFS= read -r line || [ -n "$line" ]; do
		[ -n "$line" ] || continue
		case $line in \#*) continue ;; esac
		tpath=$(printf '%s' "$line" | cut -d'|' -f1)
		if [ "$tpath" = "$dev" ]; then
			found=1
			model=$(printf '%s' "$line" | cut -d'|' -f2)
			size=$(printf '%s' "$line" | cut -d'|' -f3)
			parts=$(printf '%s' "$line" | cut -d'|' -f4)
			boot=$(printf '%s' "$line" | cut -d'|' -f5)
			break
		fi
	done <"$TABLE"
	if [ "$found" -ne 1 ]; then
		echo "kanso-install: unknown device $dev" >&2
		exit 4
	fi
else
	base=$(basename "$dev")
	case $base in
		*[!A-Za-z0-9_-]*)
			echo "kanso-install: bad device name $dev" >&2
			exit 4
			;;
	esac
	sys=/sys/class/block/$base
	if [ ! -d "$sys" ]; then
		echo "kanso-install: unknown device $dev" >&2
		exit 4
	fi
	if [ -f "$sys/partition" ]; then
		echo "kanso-install: $dev is a partition, not a disk" >&2
		exit 4
	fi
	model=$(cat "$sys/device/model" 2>/dev/null || echo unknown)
	sectors=$(cat "$sys/size" 2>/dev/null || echo 0)
	size="${sectors} sectors"
	parts=0
	for node in "$sys"/"$base"*; do
		[ -f "$node/partition" ] && parts=$((parts + 1))
	done
	if disk_skipped "$base"; then
		boot=1
	fi
fi

if [ "$boot" = "1" ]; then
	echo "kanso-install: refusing the boot disk $dev" >&2
	exit 3
fi

echo "device $dev"
echo "model $model"
echo "size $size"
echo "partitions $parts"

if [ -z "$CONFIRM" ]; then
	if [ -t 0 ]; then
		printf 'type the device name again: ' >&2
		read -r CONFIRM || CONFIRM=""
	fi
fi
if [ "$CONFIRM" != "$dev" ]; then
	echo "kanso-install: confirmation does not match" >&2
	exit 5
fi

if [ "$mode" != "apply" ]; then
	echo "kanso-install: check passed"
	exit 0
fi

# From here the script writes. image-kind was already checked.
case $dev in
	/dev/*) ;;
	*)
		echo "kanso-install: refusing a path that is not under /dev" >&2
		exit 4
		;;
esac
if [ -b "$dev" ]; then
	:
else
	echo "kanso-install: $dev is not a block device" >&2
	exit 4
fi

base=$(basename "$dev")
case $base in
	nvme*|mmcblk*|loop*) sep=p ;;
	*) sep="" ;;
esac
esp=$dev$sep"2"
rootp=$dev$sep"3"

disk_uuid=$(cat /proc/sys/kernel/random/uuid)
bios_uuid=$(cat /proc/sys/kernel/random/uuid)
esp_uuid=$(cat /proc/sys/kernel/random/uuid)
root_uuid=$(cat /proc/sys/kernel/random/uuid)

echo "kanso-install: writing GPT on $dev"
sfdisk --wipe always --wipe-partitions always "$dev" <<EOF
label: gpt
label-id: $disk_uuid
start=2048, size=2048, type=21686148-6449-6E6F-744E-656564454649, uuid=$bios_uuid, name=biosboot
start=4096, size=262144, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, uuid=$esp_uuid, name=esp
start=266240, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, uuid=$root_uuid, name=root
EOF

partx -u "$dev" || true
i=0
while [ "$i" -lt 20 ]; do
	[ -b "$esp" ] && [ -b "$rootp" ] && break
	i=$((i + 1))
	sleep 1
done
[ -b "$esp" ] && [ -b "$rootp" ] || {
	echo "kanso-install: partitions did not appear" >&2
	exit 1
}

mkfs.vfat -F 32 -n KANSO "$esp"
mkfs.ext4 -F -O ^64bit,ea_inode -L kanso "$rootp"

work=/tmp/kanso-install-$$
mkdir -p "$work/esp" "$work/root" "$work/src-esp"
mount "$esp" "$work/esp"
mount "$rootp" "$work/root"

cleanup() {
	umount "$work/src-esp" 2>/dev/null || true
	umount "$work/esp" 2>/dev/null || true
	umount "$work/root" 2>/dev/null || true
	rmdir "$work/src-esp" "$work/esp" "$work/root" "$work" 2>/dev/null || true
}
trap cleanup EXIT

echo "kanso-install: copying the root filesystem"
# BusyBox cpio can extract an archive, not create one. tar -T stores each
# path once, so a pruned directory is not walked into.
copy_root() {
	from=$1
	(
		cd "$from"
		find . -xdev \
			\( -path ./proc -o -path ./sys -o -path ./dev -o -path ./tmp \
			   -o -path ./run -o -path ./mnt \
			   -o -path ./data/kanso/dev \
			   -o -path ./var/lib/kanso/grow-root.done \) -prune -o -print \
			>"$work/files"
	)
	tar -cf - -C "$from" --no-recursion -T "$work/files" | tar -xf - -C "$work/root"
}
if [ "$kind" = live ] && [ -d /run/live/lower/bin ]; then
	# The merged / is the overlay: RAM dirt and whiteouts. The disc's
	# squashfs is the clean system. Accounts are copied after it.
	copy_root /run/live/lower
	for rel in var/lib/pgsql users data home etc/passwd etc/shadow etc/group etc/gshadow; do
		[ -e "/$rel" ] || continue
		rm -rf "$work/root/$rel"
		mkdir -p "$work/root/$(dirname "$rel")"
		if [ "$rel" = data ]; then
			(
				cd /
				find ./data -xdev \
					\( -path ./data/kanso/dev \) -prune -o -print \
					>"$work/files"
			)
			tar -cf - -C / --no-recursion -T "$work/files" | tar -xf - -C "$work/root" || {
				echo "kanso-install: could not copy /data" >&2
				exit 1
			}
		else
			tar -cf - -C / "$rel" | tar -xf - -C "$work/root" || {
				echo "kanso-install: could not copy /$rel" >&2
				exit 1
			}
		fi
	done
else
	copy_root /
fi
if [ ! -x "$work/root/bin/sh" ] || [ ! -f "$work/root/etc/kanso/image-kind" ]; then
	echo "kanso-install: copy failed" >&2
	exit 1
fi

printf '%s\n' installed >"$work/root/etc/kanso/image-kind"
# The pruned mounts are not in the archive. The kernel mounts devtmpfs on
# /dev only when the directory exists.
mkdir -p "$work/root/proc" "$work/root/sys" "$work/root/dev" \
	"$work/root/tmp" "$work/root/run" "$work/root/mnt" "$work/root/boot"

mkdir -p "$work/esp/EFI/BOOT"
if [ "$kind" = live ] && [ -f /run/live/medium/live/bzImage ]; then
	# The kernel the ISO boots has the live command line and an
	# initrd= fallback. The installed disk needs the USB command line,
	# which is the other file on the disc.
	cp /run/live/medium/live/bzImage "$work/esp/bzImage"
	cp /run/live/medium/live/bzImage "$work/esp/EFI/BOOT/BOOTX64.EFI"
	if [ -f /run/live/medium/live/microcode.cpio ]; then
		cp /run/live/medium/live/microcode.cpio "$work/esp/microcode.cpio"
	fi
else
	# The running kernel file lives on the ESP of the boot disk.
	src_root=$(findmnt -n -o SOURCE / 2>/dev/null || awk '$2=="/"{print $1; exit}' /proc/mounts)
	src_base=$(basename "$src_root")
	src_disk=$src_base
	if [ -f "/sys/class/block/$src_base/partition" ]; then
		src_disk=$(basename "$(dirname "$(readlink -f "/sys/class/block/$src_base")")")
	fi
	case $src_disk in
		nvme*|mmcblk*|loop*) src_sep=p ;;
		*) src_sep="" ;;
	esac
	src_esp=/dev/${src_disk}${src_sep}2
	# mount_server mounts the boot ESP on its own (for example /media/sda2)
	# and the kernel then refuses a second open. Use the mount that exists.
	src_mnt=""
	if [ -b "$src_esp" ]; then
		src_mnt=$(awk -v dev="$src_esp" '$1 == dev { print $2; exit }' /proc/mounts)
	fi
	if [ -z "$src_mnt" ] && [ -b "$src_esp" ]; then
		if mount -o ro "$src_esp" "$work/src-esp"; then
			src_mnt=$work/src-esp
		fi
	fi

	if [ -n "$src_mnt" ] && [ -f "$src_mnt/bzImage" ]; then
		cp "$src_mnt/bzImage" "$work/esp/bzImage"
		# UEFI loads this file itself. It is the kernel, not a bootloader.
		cp "$src_mnt/bzImage" "$work/esp/EFI/BOOT/BOOTX64.EFI"
	fi
	if [ -n "$src_mnt" ] && [ -f "$src_mnt/microcode.cpio" ]; then
		cp "$src_mnt/microcode.cpio" "$work/esp/microcode.cpio"
	fi
fi
if [ ! -f "$work/esp/EFI/BOOT/BOOTX64.EFI" ]; then
	echo "kanso-install: the boot disk has no kernel to copy" >&2
	exit 1
fi
cmp -s "$work/esp/bzImage" "$work/esp/EFI/BOOT/BOOTX64.EFI" || {
	echo "kanso-install: EFI stub is not the kernel" >&2
	exit 1
}
if find "$work/esp" \( -iname 'grub.cfg' -o -iname 'grubenv' \) -print | grep -q .; then
	echo "kanso-install: the EFI system partition must not contain GRUB" >&2
	exit 1
fi

cmdline="root=PARTUUID=$root_uuid rw rootwait console=tty0 console=ttyS0,115200 amdgpu.cik_support=1 radeon.cik_support=0"

# BIOS only. The modules in the image are already patched so boot.img
# does not print "GRUB " and diskboot does not print "loading".
initrd=no
if [ -f "$work/esp/microcode.cpio" ]; then
	initrd=yes
fi
bios_config "$root_uuid" "$initrd" >"$work/embedded.cfg"
assert_silent "$work/embedded.cfg"

GRUB_DIR=""
for d in /lib/grub/i386-pc /usr/lib/grub/i386-pc; do
	[ -f "$d/boot.img" ] && GRUB_DIR=$d && break
done
[ -n "$GRUB_DIR" ] || { echo "kanso-install: i386-pc GRUB modules missing" >&2; exit 1; }
grub-mkimage -d "$GRUB_DIR" -O i386-pc -o "$work/core.img" \
	-c "$work/embedded.cfg" -p /EFI/BOOT \
	biosdisk part_gpt fat search search_fs_file linux vbe boot
cp "$GRUB_DIR/boot.img" "$work/boot.img"
embed=/usr/lib/kanso/kanso-grub-embed.sh
[ -x "$embed" ] || { echo "kanso-install: $embed missing" >&2; exit 1; }
"$embed" "$work/boot.img" "$work/core.img" 2048

# The disk is not mounted for these writes. boot.img is the first sector,
# below byte 440. core.img is the BIOS boot partition at 1 MiB.
umount "$work/src-esp" 2>/dev/null || true
umount "$work/esp"
umount "$work/root"
trap - EXIT
rmdir "$work/src-esp" "$work/esp" "$work/root" 2>/dev/null || true
# First 440 bytes only. Bytes 440-511 are the protective MBR sfdisk wrote.
dd if="$work/boot.img" of="$dev" bs=440 count=1 conv=notrunc status=none
core_bytes=$(wc -c <"$work/core.img")
if [ "$core_bytes" -gt 1048576 ]; then
	echo "kanso-install: core.img does not fit the BIOS boot partition" >&2
	exit 1
fi
dd if="$work/core.img" of="$dev" bs=512 seek=2048 conv=notrunc status=none

if [ -d /sys/firmware/efi ]; then
	# The built-in command line still names the USB root. This entry's
	# command line is appended, and the last root= is the new disk.
	if [ ! -d /sys/firmware/efi/efivars ]; then
		mkdir -p /sys/firmware/efi/efivars
	fi
	mount -t efivarfs efivarfs /sys/firmware/efi/efivars 2>/dev/null || true
	echo "kanso-install: EFI boot entry for the kernel stub"
	# The built-in command line still names the USB root. This entry is
	# appended, and the last root= is the new disk. There is no GRUB here.
	efibootmgr --create --disk "$dev" --part 2 --label Kanso \
		--loader '\EFI\BOOT\BOOTX64.EFI' --unicode "$cmdline" || {
		echo "kanso-install: efibootmgr failed; the installed disk would still boot the USB root" >&2
		exit 1
	}
fi

sync
echo "kanso-install: installed onto $dev root PARTUUID=$root_uuid"
exit 0
