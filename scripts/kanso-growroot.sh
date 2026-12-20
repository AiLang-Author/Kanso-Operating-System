#!/bin/sh
# Grow the last partition and its ext filesystem to the disk, once.
# A disk smaller than the image is left alone. The stamp is written either
# way so the next boot does not try again. A whole-disk root (the QEMU
# -kernel /dev/vda image) is not a partition: skip it and do not stamp.
set -u

stamp=/var/lib/kanso/grow-root.done
log() {
	echo "$*"
	mkdir -p /var/log
	echo "$*" >>/var/log/kanso-grow.txt
}
# Boot runs it once. --again (kanso-growroot, after the disk changed or a
# first try was skipped) checks the layout again whatever the stamp says.
if [ -f "$stamp" ] && [ "${1:-}" != --again ]; then
	log "grow-root: already done"
	exit 0
fi

root=$(findmnt -n -o SOURCE / 2>/dev/null || true)
if [ -z "$root" ]; then
	root=$(awk '$2=="/"{print $1; exit}' /proc/mounts)
fi
case $root in
	/dev/*) ;;
	*)
		log "grow-root: root $root is not a device node; not resizing"
		exit 0
		;;
esac

part=$(basename "$root")
if [ ! -f "/sys/class/block/$part/partition" ]; then
	log "grow-root: $root is the whole disk; not resizing"
	exit 0
fi

sys=$(readlink -f "/sys/class/block/$part")
disk=$(basename "$(dirname "$sys")")
if [ ! -f "/sys/class/block/$disk/size" ]; then
	log "grow-root: cannot find the disk for $part"
	exit 0
fi

partnum=$(cat "/sys/class/block/$part/partition")
part_start=$(cat "/sys/class/block/$part/start")
part_size=$(cat "/sys/class/block/$part/size")
disk_size=$(cat "/sys/class/block/$disk/size")
part_end=$((part_start + part_size))

mkdir -p /var/lib/kanso

# Another partition begins at or after this one: do not eat it.
for node in /sys/class/block/"$disk"/"$disk"*; do
	[ -f "$node/start" ] || continue
	other=$(basename "$node")
	[ "$other" = "$part" ] && continue
	ostart=$(cat "$node/start")
	if [ "$ostart" -ge "$part_end" ]; then
		log "grow-root: $part is not the last partition; not resizing"
		echo "not last" >"$stamp"
		exit 0
	fi
done

if [ "$disk_size" -lt "$part_end" ]; then
	log "disk is smaller than the image; not shrinking"
	echo "smaller" >"$stamp"
	exit 0
fi

# 2048 sectors is 1 MiB, enough for the backup GPT and not worth a resize.
free=$((disk_size - part_end))
if [ "$free" -lt 2048 ]; then
	log "grow-root: nothing to do"
	echo "nothing" >"$stamp"
	exit 0
fi

dev=/dev/$disk
# A larger stick still has the image's backup GPT at the old end.
sfdisk --relocate gpt-bak-std "$dev" || echo "grow-root: relocate failed; trying the resize anyway" >&2

printf ', +\n' | sfdisk --no-reread -N "$partnum" "$dev"
partx -u "$dev" || true
# The partition node may already be mounted. resize2fs uses the new size
# after partx. blockdev --rereadpt fails on a mounted disk; ignore that.
resize2fs "$root"
sync
echo "grew" >"$stamp"
log "grow-root: grew $root"
exit 0
