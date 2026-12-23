#!/bin/sh
# Put App Store on the desktop of every account, live or installed.
# first_login runs this as the signed-in account. The desktop is in the
# VFS, so the link is written with copyattr, as os_installer.sh does.
# This script exits 0 either way. first_login stops if a script fails.
set -u

[ -x /usr/bin/Depot ] || exit 0
command -v copyattr >/dev/null 2>&1 || exit 0
desk=$(finddir B_DESKTOP_DIRECTORY 2>/dev/null) || exit 0
[ -n "$desk" ] || exit 0

tmp=$(mktemp -d /tmp/kanso-app-store.XXXXXX) || exit 0
ln -s /usr/bin/Depot "$tmp/App Store"
copyattr -d "$tmp/App Store" "$desk/App Store" >/dev/null 2>&1 || true
rm -rf "$tmp"
exit 0
