#!/bin/sh
# kanso-mimescan NAME (guest: /usr/lib/kanso/kanso-mimescan)
#
# One-time MIME type scan for untyped files in a user's home.
# Runs in the background from kanso-home-setup after an update or
# restore. Files that arrived without BEOS:TYPE (Downloads, cp, rsync,
# backup restore) get sniffed and typed so Tracker shows their real
# icons and thumbnails.
#
# Scans user-facing directories one level deep, not code trees. The
# stamp prevents re-running on every boot; delete it to force a rescan.
set -eu
name=${1:?account name}
home=${KANSO_HOME_ROOT:-/users}/$name
stamp=$home/.config/kanso/.mimescan-done

[ -d "$home" ] || exit 0
[ -f "$stamp" ] && exit 0

i=0
while ! pidof registrar >/dev/null 2>&1 && [ "$i" -lt 60 ]; do
    sleep 1
    i=$((i + 1))
done
pidof registrar >/dev/null 2>&1 || exit 1

typed=0
scan_dir() {
    [ -d "$1" ] || return 0
    find "$1" -maxdepth 1 -type f | while IFS= read -r f; do
        catattr BEOS:TYPE "$f" >/dev/null 2>&1 && continue
        mimeset -F "$f" 2>/dev/null && typed=$((typed + 1)) || true
    done
}

for d in Downloads Documents Desktop Pictures Music Videos; do
    scan_dir "$home/$d"
done
scan_dir "$home"

mkdir -p "$home/.config/kanso"
date > "$stamp"
[ "$typed" -gt 0 ] && echo "kanso-mimescan: typed $typed files in $home"
exit 0
