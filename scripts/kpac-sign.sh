#!/bin/sh
# Check, sign and verify KPac files.
#   scripts/kpac-sign.sh <kpac>... [--key <pem>] [--pub <raw public key>]
# Each unsigned package is unpacked and checked with kpac-self-contained.py
# --check before anything is signed: every ELF is built by the Kanso GCC
# major version (13, buildroot's and the SDK's), finds its own libraries, and needs
# no symbol version the base system lacks. One failing package stops the
# run, and nothing is signed. A package that already has a signature is
# verified only.
# The private key is read by kpac and is not copied.
# KPAC names the kpac binary (default: kpac on PATH). KPAC_CHECK_DIR is
# where packages are unpacked for the check (default /dev/shm: tmpfs keeps
# the large icon attributes that a host ext4 refuses).

set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
key=${HOME}/kanso-keys/kanso-packages-2026.key
pub=$root/config/buildroot/board/kanso/qemu-x86_64/rootfs_overlay/usr/share/kanso/keys/kanso-packages-2026.pub
kpac=${KPAC:-kpac}
check_dir=${KPAC_CHECK_DIR:-/dev/shm}
checker=$root/scripts/kpac-self-contained.py

usage() {
	echo "kpac-sign: usage: kpac-sign.sh <kpac>... [--key <pem>] [--pub <raw>]" >&2
	exit 1
}

files=
while [ $# -gt 0 ]; do
	case $1 in
	--key)
		[ $# -ge 2 ] || usage
		key=$2
		shift 2
		;;
	--pub)
		[ $# -ge 2 ] || usage
		pub=$2
		shift 2
		;;
	-*)
		usage
		;;
	*)
		files="$files
$1"
		shift
		;;
	esac
done
[ -n "$files" ] || usage
command -v "$kpac" >/dev/null 2>&1 || {
	echo "kpac-sign: no kpac binary; set KPAC=<path to kpac>" >&2
	exit 1
}

signed() {
	[ "$("$kpac" info "$1" | awk -F '	' '$1 == "signature" { print $2; exit }')" = present ]
}

check_one() {
	dir=$(mktemp -d "$check_dir/kpac-sign-XXXXXX")
	status=0
	if ! "$kpac" extract "$1" --dest "$dir" >/dev/null; then
		echo "kpac-sign: $1: cannot unpack for the check" >&2
		status=1
	elif ! python3 -I "$checker" "$dir" --check; then
		echo "kpac-sign: $1: fails the package check above" >&2
		status=1
	fi
	rm -rf "$dir"
	return $status
}

oldifs=$IFS
IFS='
'
need=
bad=0
for f in $files; do
	[ -n "$f" ] || continue
	if signed "$f"; then
		continue
	fi
	if check_one "$f"; then
		need="$need
$f"
	else
		bad=1
	fi
done
IFS=$oldifs
if [ $bad -ne 0 ]; then
	echo "kpac-sign: nothing signed" >&2
	exit 1
fi

if [ -n "$need" ]; then
	set --
	IFS='
'
	for f in $need; do
		[ -n "$f" ] || continue
		set -- "$@" "$f"
	done
	IFS=$oldifs
	"$kpac" sign --key "$key" "$@"
fi

IFS='
'
for f in $files; do
	[ -n "$f" ] || continue
	"$kpac" verify --key "$pub" "$f"
done
