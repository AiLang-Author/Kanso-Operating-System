#!/bin/sh
# Compile the Haiku text keymaps and install the binaries plus names.txt.
# usage: build-keymaps.sh DEST_DIR
#
# HOSTCC, when set, is the host compiler and may be more than one word
# ("ccache gcc"). $CC is left alone: a cross build puts the target compiler
# there, and this tool has to run while the image is staged.
set -e

DEST=$1
[ -n "$DEST" ] || {
	echo "usage: $0 DEST_DIR" >&2
	exit 2
}

ROOT=$(cd "$(dirname "$0")/../../../.." && pwd)
TEXT=$ROOT/src/haiku-upstream/src/data/keymaps
NAMES=$ROOT/src/kanso/data/keymaps/names.txt
SRC=$ROOT/src/kanso/tools/keymap/keymap.c

[ -d "$TEXT" ] && [ -f "$NAMES" ] && [ -f "$SRC" ] || {
	echo "keymap: missing sources under $ROOT" >&2
	exit 1
}

if [ -n "$HOSTCC" ]; then
	# shellcheck disable=SC2086
	hostcc() { $HOSTCC "$@"; }
else
	hostcc() { cc "$@"; }
fi

tool=$(mktemp)
trap 'rm -f "$tool"' EXIT
hostcc -O2 -Wall -Wextra -Werror -o "$tool" "$SRC"

out=$DEST/usr/share/kanso/Keymaps
mkdir -p "$out"
n=0
while IFS=$(printf '\t') read -r label file flag title; do
	[ -n "$label" ] || continue
	case "$label" in \#*) continue ;; esac
	case "$file" in
		*/*|..|.*|*..*)
			echo "keymap: bad name $file" >&2
			exit 1
			;;
	esac
	[ -f "$TEXT/$file" ] || {
		echo "keymap: missing $file" >&2
		exit 1
	}
	"$tool" -c "$TEXT/$file" -o "$out/$file"
	n=$((n + 1))
done < "$NAMES"

[ "$n" -eq 69 ] || {
	echo "keymap: expected 69 maps, installed $n" >&2
	exit 1
}
install -m 0644 "$NAMES" "$out/names.txt"

# AZERTY and QWERTZ, checked on the Haiku key numbers the login screen
# translates. keymap -n prints "len=1 <char>" for a one-byte entry.
check() {
	"$tool" -n "$1" "$2" | grep -q "$3" || {
		echo "keymap: $1 key $2 did not show $3" >&2
		"$tool" -n "$1" "$2" >&2
		exit 1
	}
}
check "$out/French.keymap" 0x27 "len=1 a"
check "$out/French.keymap" 0x3c "len=1 q"
check "$out/German.keymap" 0x2c "len=1 z"
check "$out/German.keymap" 0x4c "len=1 y"
check "$out/US.keymap" 0x27 "len=1 q"
echo "keymap: installed $n layouts"
