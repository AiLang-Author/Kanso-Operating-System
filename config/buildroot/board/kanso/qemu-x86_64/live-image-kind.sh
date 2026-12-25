#!/bin/sh
# Buildroot post-fakeroot hook. $1 is the target directory.
# Runs after check-system-owner.sh, still inside fakeroot, so this file
# is owned by root. Both rootfs images are packed from this tree.
# post-image.sh removes it from the ext2 (the QEMU image has no kind)
# and writes image-kind=usb onto the USB copy. The squashfs keeps live.
# It also locks root in both images ("!" in /etc/shadow). post-image.sh
# puts the empty password back on the QEMU ext2 only, for the dev loop.
# Do not run mksquashfs here: that would run as the build user.
set -e
TARGET_DIR=$1
[ -n "$TARGET_DIR" ] || { echo "live-image-kind: need the target dir" >&2; exit 1; }
install -d -m 0755 "$TARGET_DIR/etc/kanso"
printf '%s\n' live >"$TARGET_DIR/etc/kanso/image-kind"
chmod 0644 "$TARGET_DIR/etc/kanso/image-kind"
echo "live-image-kind: squashfs image-kind is live"
[ -f "$TARGET_DIR/etc/shadow" ] || { echo "live-image-kind: no etc/shadow" >&2; exit 1; }
sed -i 's/^root:[^:]*:/root:!:/' "$TARGET_DIR/etc/shadow"
grep -q '^root:!:' "$TARGET_DIR/etc/shadow" || { echo "live-image-kind: root was not locked" >&2; exit 1; }
echo "live-image-kind: root is locked"
