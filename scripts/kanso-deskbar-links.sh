#!/bin/sh
# Fill /usr/share/kanso/{apps,preferences,demos} and the Deskbar menu
# from the binaries staged in DEST/usr/bin.
#
# Canonical links are relative, so they resolve inside a staging root
# and on the guest:
#   apps/Name        -> ../../../bin/<binary>
#   menu/.../Name    -> ../../../apps/Name   (or preferences/, demos/)
# /usr/share/kanso/apps is three levels above /usr/bin.
# /usr/share/kanso/deskbar/menu/<submenu> is three levels above
# /usr/share/kanso. Kanso's menu is one level deeper.
#
# It also writes $SHARE/deskbar/applications.tab, one line per menu entry:
#   <section>\t<menu name>\t/usr/bin/<binary>
# section is the menu folder (Productivity, Preferences, ...). AOS Init
# loads it into PG's applications table at boot, with each binary's
# signature and icon, and Deskbar builds those menus from one FileTree
# request (APPS) instead of reading every entry.
#
# usage: kanso-deskbar-links.sh DEST CATEGORIES
set -eu

DEST=${1:?}
CATEGORIES=${2:?}
BIN=$DEST/usr/bin
SHARE=$DEST/usr/share/kanso
APPS=$SHARE/apps
PREFS=$SHARE/preferences
DEMOS=$SHARE/demos
MENU=$SHARE/deskbar/menu
LIST=$SHARE/deskbar/applications.tab

INET="$MENU/Internet & Networking"
MEDIA="$MENU/Graphics & Media"
PROD="$MENU/Productivity"
DEV="$MENU/Development"
GAMES="$MENU/Games"
UTIL="$MENU/Utilities"
SYS="$MENU/System"

mkdir -p "$APPS" "$PREFS" "$DEMOS" \
	"$INET" "$MEDIA" "$PROD" "$DEV" "$GAMES" "$UTIL" "$SYS" \
	"$MENU/Desktop applets" "$MENU/Preferences" "$MENU/Demos"

# The links are generated. Drop the previous run's, so a program that
# left the menu (or the image) leaves no stale entry.
find "$APPS" "$PREFS" "$DEMOS" \
	"$INET" "$MEDIA" "$PROD" "$DEV" "$GAMES" "$UTIL" "$SYS" \
	"$MENU/Desktop applets" "$MENU/Preferences" "$MENU/Demos" \
	-mindepth 1 -maxdepth 1 -type l -delete

map=$(mktemp)
rows=$(mktemp)
trap 'rm -f "$map" "$rows"' EXIT
awk '
	/^[[:space:]]*#/ || /^[[:space:]]*$/ { next }
	{
		cat = $1
		bin = $2
		name = ""
		for (i = 3; i <= NF; i++) {
			if (name != "")
				name = name " "
			name = name $i
		}
		if (name == "")
			name = bin
		print bin "|" cat "|" name
	}
' "$CATEGORIES" >"$map"

lookup() {
	awk -F '|' -v b="$1" '
		$1 == b { print $2 "|" $3; found = 1; exit }
		END { if (!found) exit 1 }
	' "$map"
}

link_one() {
	# $1 directory of the canonical link, $2 menu directory,
	# $3 canonical relative prefix (apps, preferences, demos),
	# $4 binary name, $5 menu name
	ln -sfn "../../../bin/$4" "$1/$5"
	ln -sfn "../../../$3/$5" "$2/$5"
	printf '%s\t%s\t/usr/bin/%s\n' "${2##*/}" "$5" "$4" >>"$rows"
}

for path in "$BIN"/*; do
	[ -e "$path" ] || continue
	[ -f "$path" ] || [ -L "$path" ] || continue
	bin=${path##*/}
	case "$bin" in
		kanso-*) continue ;;
	esac
	if line=$(lookup "$bin"); then
		cat=${line%%|*}
		menu=${line#*|}
	elif ! grep -qaF .kanso.rsrc "$path"; then
		# No Kanso resources (no app signature, no icon): a
		# command-line tool from buildroot or a CLI port.
		continue
	else
		echo "kanso-deskbar: $bin is not in the deskbar category file; adding it to Utilities" >&2
		cat=utilities
		menu=$bin
	fi
	case "$cat" in
		skip) continue ;;
		internet)
			link_one "$APPS" "$INET" apps "$bin" "$menu" ;;
		media)
			link_one "$APPS" "$MEDIA" apps "$bin" "$menu" ;;
		productivity)
			link_one "$APPS" "$PROD" apps "$bin" "$menu" ;;
		development)
			link_one "$APPS" "$DEV" apps "$bin" "$menu" ;;
		games)
			link_one "$APPS" "$GAMES" apps "$bin" "$menu" ;;
		utilities)
			link_one "$APPS" "$UTIL" apps "$bin" "$menu" ;;
		system)
			link_one "$APPS" "$SYS" apps "$bin" "$menu" ;;
		applets)
			link_one "$APPS" "$MENU/Desktop applets" apps "$bin" "$menu" ;;
		preferences)
			link_one "$PREFS" "$MENU/Preferences" preferences "$bin" "$menu" ;;
		demos)
			link_one "$DEMOS" "$MENU/Demos" demos "$bin" "$menu" ;;
		*)
			echo "kanso-deskbar: unknown category '$cat' for $bin" >&2
			exit 1 ;;
	esac
done
LC_ALL=C sort "$rows" >"$LIST"
