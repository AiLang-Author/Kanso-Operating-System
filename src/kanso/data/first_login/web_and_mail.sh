#!/bin/sh
# Put Iceweasel and Mail Hound on the desktop of every account, live or
# installed. first_login runs this as the signed-in account. The desktop is
# in the VFS, so each link is written with copyattr, as app_store.sh does.
# This script exits 0 either way. first_login stops if a script fails.
set -u

command -v copyattr >/dev/null 2>&1 || exit 0
desk=$(finddir B_DESKTOP_DIRECTORY 2>/dev/null) || exit 0
[ -n "$desk" ] || exit 0

tmp=$(mktemp -d /tmp/kanso-web-mail.XXXXXX) || exit 0
for pair in "Iceweasel:/usr/bin/Iceweasel" "Mail Hound:/usr/bin/Mailhound"; do
	label=${pair%%:*}
	target=${pair#*:}
	[ -x "$target" ] || continue
	ln -s "$target" "$tmp/$label"
	copyattr -d "$tmp/$label" "$desk/$label" >/dev/null 2>&1 || true
done
rm -rf "$tmp"
exit 0
