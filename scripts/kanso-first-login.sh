#!/bin/sh
# Kanso's first_login: run every script in the first_login directory once per
# user, after Deskbar is up. Kanso's launch_daemon does this at the first login;
# Kanso's Init starts it as the 'first_login' service (restart_policy 'never').
# Guest path: /usr/lib/kanso/kanso-first-login; scripts in
# /usr/lib/kanso/first_login/.
DIR=/usr/lib/kanso/first_login
SETTINGS=$(finddir B_USER_SETTINGS_DIRECTORY 2>/dev/null) || SETTINGS=
[ -n "$SETTINGS" ] || SETTINGS=$HOME/config/settings
MARKER=$SETTINGS/first_login_done

# A session's home is in the VFS, which only Kanso programs see. The
# marker is written and read with copyattr and catattr for that reason;
# [ -e ] still finds a marker on the local disk from an earlier boot.
marker_present() {
	[ -e "$MARKER" ] && return 0
	catattr kanso:first_login "$MARKER" >/dev/null 2>&1
}

marker_write() {
	mkdir -p "$SETTINGS" 2>/dev/null
	empty=$(mktemp) || return 1
	copyattr -d "$empty" "$MARKER"
	rm -f "$empty"
	addattr -t int32 kanso:first_login 1 "$MARKER"
}

marker_present && exit 0

# Replicants need Deskbar's shelf. desklink --list answers once Deskbar runs.
i=0
while [ $i -lt 60 ]; do
	desklink --list >/dev/null 2>&1 && break
	sleep 1
	i=$((i + 1))
done
# No Deskbar (no display came up): leave the marker unset so the next boot
# tries again.
desklink --list >/dev/null 2>&1 || exit 1

# One script that hangs must not keep the others from running: R4 lost
# every desktop icon to a desklink --add-volume that never returned.
for s in "$DIR"/*.sh; do
	[ -f "$s" ] || continue
	timeout 60 sh "$s"
	[ $? -eq 124 ] && echo "kanso-first-login: ${s##*/} took over 60 s and was stopped" >&2
done
marker_write
