#!/bin/sh
# On a live USB or the live ISO, put OS Installer on the desktop and open it once.
# first_login runs this as the signed-in account. The window asks the
# root helper to write the disk. An installed system keeps no icon.
# This script exits 0 either way. first_login stops if a script fails.
set -u

kind=""
if [ -f /etc/kanso/image-kind ]; then
	kind=$(cat /etc/kanso/image-kind 2>/dev/null || true)
fi
[ "$kind" = usb ] || [ "$kind" = live ] || exit 0

desk=$(finddir B_DESKTOP_DIRECTORY 2>/dev/null) || desk=
if [ -n "$desk" ] && command -v copyattr >/dev/null 2>&1; then
	tmp=$(mktemp -d /tmp/kanso-os-installer.XXXXXX) || tmp=
	if [ -n "$tmp" ]; then
		ln -s /usr/bin/Installer "$tmp/OS Installer"
		copyattr -d "$tmp/OS Installer" "$desk/OS Installer" >/dev/null 2>&1 || true
		rm -rf "$tmp"
	fi
fi

if [ -x /usr/bin/Installer ]; then
	if command -v setsid >/dev/null 2>&1; then
		setsid /usr/bin/Installer </dev/null >/dev/null 2>&1 &
	else
		/usr/bin/Installer </dev/null >/dev/null 2>&1 &
	fi
fi
exit 0
