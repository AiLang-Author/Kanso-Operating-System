#!/bin/sh
# Buildroot post-fakeroot hook. $1 = target dir, with the image's final owners.
# Root owns every system file, and no account can write one. kanso-jaild
# refuses to start a jailed program when the program or a parent folder is
# writable by an account (the App Store, Iceweasel, ...), so an image that
# breaks this rule ships apps that do not start. The build stops here instead.
set -e
TARGET_DIR="$1"

# Shared library packages install under this folder. Root owns it and
# the mode is 0755. The find below rejects any other owner or a write
# bit for someone other than root.
mkdir -p "$TARGET_DIR/usr/lib/kanso/lib"
chmod 0755 "$TARGET_DIR/usr/lib/kanso/lib"

bad="$(cd "$TARGET_DIR" && find bin sbin lib lib64 usr opt pkg \
	-xdev \( -type f -o -type d \) \
	\( ! -uid 0 -o -perm -0002 -o \( -perm -0020 ! -gid 0 \) \) \
	-print 2>/dev/null | head -50)"

if [ -n "$bad" ]; then
	echo "check-system-owner: system files an account could write:" >&2
	printf '%s\n' "$bad" >&2
	exit 1
fi
echo "check-system-owner: system files are root's"
