#!/bin/sh
# Build the system MIME database and the Deskbar directory attributes
# in the guest (installed as /usr/lib/kanso/kanso-bootattrs). AOS Init
# runs it before kanso-svc.
#
# Both are xattrs. xattrs do not survive the staging copy, buildroot's
# rsync, or the dev loop's tar, so the build ships compiled resources
# and this script writes the attributes:
#   1. resattr each /usr/share/kanso/mime_db-src/<super>.rsrc onto the
#      directory <super>, and each <super>/<sub>.rsrc onto the file
#      <super>/<sub> (Kanso's src/data/mime_db/Jamfile does the same).
#   2. mimeset --mimedb over /usr/bin: copies each app's resources to
#      attributes, then enters the app signatures.
#   3. resattr the directory-attrs resources onto the Deskbar menu
#      directories, the apps and preferences directories, and
#      BEOS:TYPE on menu_entries.
#   4. apply /usr/share/kanso/default-apps: META:PREF_APP for the
#      shipped defaults, only where the current signature is empty
#      or a placeholder. A FileTypes choice is kept.
# It rebuilds only when those sources or /usr/bin changed since the
# last run. An unchanged boot still applies the defaults file.
#
# usage: kanso-bootattrs [--force]
set -eu

SRC=/usr/share/kanso/mime_db-src
DB=/usr/share/kanso/mime_db
ATTR=/usr/share/kanso/directory_attrs-src
DESK=/usr/share/kanso/deskbar
MENU=$DESK/menu
STAMP=$DB/.kanso-built
# Overridable so a host test can source this script.
CATATTR=${KANSO_CATATTR:-/usr/bin/catattr}
ADDATTR=${KANSO_ADDATTR:-/usr/bin/addattr}
DEFAULTS=${KANSO_DEFAULT_APPS:-/usr/share/kanso/default-apps}
# Shipped placeholders. They name apps this image does not install, so
# they are not a FileTypes choice. Any other signature is kept.
# Haiku-WebPositive is the name from before the Kanso rename.
# Be-MAIL is the mailto handler from before Mail Hound.
PLACEHOLDERS="application/x-vnd.Haiku-WebPositive application/x-vnd.Kanso-WebPositive application/x-vnd.beunited.pe application/x-vnd.Be-MAIL"

pref_sig() {
	# catattr fails when the attribute is absent. set -e must not abort.
	out=""
	out=$("$CATATTR" -d META:PREF_APP "$1" 2>/dev/null) || return 0
	printf '%s' "$out" | tr -d '\000\n'
}

is_placeholder() {
	for p in $PLACEHOLDERS; do
		[ "$1" = "$p" ] && return 0
	done
	return 1
}

# Write one default only where the preferred app is empty or a placeholder.
# A signature FileTypes wrote later stays. set is not used: it would
# replace the script's own arguments.
apply_defaults() {
	root=$1
	[ -d "$root" ] || return 0
	[ -f "$DEFAULTS" ] || return 0
	while IFS= read -r line || [ -n "$line" ]; do
		case $line in
			''|\#*) continue ;;
		esac
		type=${line%%[[:space:]]*}
		sig=${line#*"$type"}
		sig=${sig#[[:space:]]}
		[ -n "$type" ] && [ -n "$sig" ] || continue
		case $sig in
			*[[:space:]]*) continue ;;
		esac
		node=$root/$type
		[ -e "$node" ] || continue
		cur=$(pref_sig "$node")
		if [ -n "$cur" ] && ! is_placeholder "$cur"; then
			continue
		fi
		"$ADDATTR" -c MSIG META:PREF_APP "$sig" "$node"
	done <"$DEFAULTS"
}

# A rebuild replaces the database. Carry every preferred app forward
# first, then apply_defaults replaces only the placeholders.
copy_pref() {
	# Names here must not be old or new: this runs inside carry_prefs,
	# and a /bin/sh function shares the caller's variables.
	srcnode=$1
	dstnode=$2
	[ -e "$srcnode" ] && [ -e "$dstnode" ] || return 0
	sig=$(pref_sig "$srcnode")
	[ -n "$sig" ] || return 0
	"$ADDATTR" -c MSIG META:PREF_APP "$sig" "$dstnode"
}

carry_prefs() {
	old=$1
	new=$2
	[ -d "$old" ] || return 0
	list=$(mktemp)
	find "$old" -mindepth 1 \( -type f -o -type d \) ! -name '.*' >"$list" || {
		rm -f "$list"
		return 0
	}
	while IFS= read -r node; do
		[ -n "$node" ] || continue
		rel=${node#"$old"/}
		copy_pref "$node" "$new/$rel" || true
	done <"$list"
	rm -f "$list"
}

# mimeset of 2026.4 opens a program for writing, and Linux refuses that while
# it runs. The Installer's root helper starts with every boot, so the
# Installer never got its icon. Do each running program through a copy.
busy_programs() {
	copies=$1.busy
	rm -rf "$copies"
	mkdir -p "$copies"
	for exe in /proc/[0-9]*/exe; do
		prog=$(readlink "$exe" 2>/dev/null) || continue
		case $prog in
			/usr/bin/*) ;;
			*) continue ;;
		esac
		[ -f "$prog" ] && [ ! -e "$copies/${prog##*/}" ] || continue
		cp "$prog" "$copies/" || continue
	done
	mimeset --mimedb "$1" --all -f "$copies" || true
	for copy in "$copies"/*; do
		[ -f "$copy" ] && [ -f "/usr/bin/${copy##*/}" ] || continue
		copyattr "$copy" "/usr/bin/${copy##*/}" || true
	done
	rm -rf "$copies"
}

# A test sources the script to call the functions above.
if [ "${KANSO_BOOTATTRS_LIB:-}" = 1 ]; then
	return 0
fi

[ -d "$SRC" ] || [ -d "$ATTR" ] || exit 0

if [ "${1:-}" != "--force" ] && [ -f "$STAMP" ]; then
	set --
	[ -d "$SRC" ] && set -- "$@" "$SRC"
	[ -d /usr/bin ] && set -- "$@" /usr/bin
	[ -d "$ATTR" ] && set -- "$@" "$ATTR"
	[ -e "$DESK" ] && set -- "$@" "$DESK"
	if [ $# -gt 0 ] && [ -z "$(find "$@" -newer "$STAMP" | head -n 1)" ]; then
		apply_defaults "$DB"
		exit 0
	fi
fi

if [ -d "$SRC" ]; then
	NEW=$DB.new
	rm -rf "$NEW"
	mkdir -p "$NEW"
	for super in "$SRC"/*.rsrc; do
		[ -f "$super" ] || continue
		name=${super##*/}
		name=${name%.rsrc}
		mkdir -p "$NEW/$name"
		resattr -O -o "$NEW/$name" "$super"
		[ -d "$SRC/$name" ] || continue
		for sub in "$SRC/$name"/*.rsrc; do
			[ -f "$sub" ] || continue
			t=${sub##*/}
			resattr -O -o "$NEW/$name/${t%.rsrc}" "$sub"
		done
	done
	if [ -d /usr/bin ]; then
		mimeset --mimedb "$NEW" --all -f /usr/bin
		busy_programs "$NEW"
	fi
	if [ -d "$DB" ]; then
		carry_prefs "$DB" "$NEW"
	fi
	apply_defaults "$NEW"
	rm -rf "$DB.old"
	[ -d "$DB" ] && mv "$DB" "$DB.old"
	mv "$NEW" "$DB"
	rm -rf "$DB.old"
else
	mkdir -p "$DB"
fi

mkdir -p "$MENU/Internet & Networking" "$MENU/Graphics & Media" \
	"$MENU/Productivity" "$MENU/Development" "$MENU/Games" \
	"$MENU/Utilities" "$MENU/System" \
	"$MENU/Desktop applets" "$MENU/Preferences" "$MENU/Demos" \
	/usr/share/kanso/apps /usr/share/kanso/preferences

apply() {
	[ -f "$1" ] || return 0
	[ -e "$2" ] || return 0
	resattr -O -o "$2" "$1"
}

if [ -d "$ATTR" ]; then
	apply "$ATTR/deskbar-applets.rsrc" "$MENU/Desktop applets"
	apply "$ATTR/deskbar-preferences.rsrc" "$MENU/Preferences"
	apply "$ATTR/deskbar-demos.rsrc" "$MENU/Demos"
	apply "$ATTR/system-apps.rsrc" /usr/share/kanso/apps
	apply "$ATTR/system-preferences.rsrc" /usr/share/kanso/preferences
	apply "$ATTR/menu_entries.rsrc" "$DESK/menu_entries"
fi

touch "$STAMP"
echo "kanso-bootattrs: $(find "$DB" | wc -l) mime entries"
