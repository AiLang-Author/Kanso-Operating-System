#!/bin/sh
# Publish signed KPac files.
#   scripts/kpac-publish.sh <kpac>... --host <ssh target> --category <name>
#       [--key <pem>] [--pub <raw public key>]
# The ssh host is an argument. No server address is stored in this file.
# The private key is read by kpac and is not copied.

set -eu

version=2026.4
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
key=${HOME}/kanso-keys/kanso-packages-2026.key
pub=$root/config/buildroot/board/kanso/qemu-x86_64/rootfs_overlay/usr/share/kanso/keys/kanso-packages-2026.pub
host=
category=
kpac=${KPAC:-kpac}

usage() {
	echo "kpac-publish: usage: kpac-publish.sh <kpac>... --host <ssh target> --category <name> [--key <pem>] [--pub <raw>]" >&2
	exit 1
}

files=
while [ $# -gt 0 ]; do
	case $1 in
	--host)
		[ $# -ge 2 ] || usage
		host=$2
		shift 2
		;;
	--category)
		[ $# -ge 2 ] || usage
		category=$2
		shift 2
		;;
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
	--)
		shift
		break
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
while [ $# -gt 0 ]; do
	files="$files
$1"
	shift
done

[ -n "$host" ] && [ -n "$category" ] && [ -n "$files" ] || usage

set --
oldifs=$IFS
IFS='
'
for f in $files; do
	[ -n "$f" ] || continue
	set -- "$@" "$f"
done
IFS=$oldifs
[ $# -ge 1 ] || usage

# A second sign is rejected. Leave an archive that already has a signature.
need=
for f in "$@"; do
	sig=$("$kpac" info "$f" | awk -F '	' '$1 == "signature" { print $2; exit }')
	if [ "$sig" != "present" ]; then
		need="$need
$f"
	fi
done
if [ -n "$need" ]; then
	set --
	IFS='
'
	for f in $need; do
		[ -n "$f" ] || continue
		set -- "$@" "$f"
	done
	IFS=$oldifs
	# kpac-sign.sh checks each package (Kanso toolchain, own libraries,
	# base symbol versions) and signs none if one fails.
	KPAC=$kpac "$root/scripts/kpac-sign.sh" --key "$key" --pub "$pub" "$@"
	set --
	IFS='
'
	for f in $files; do
		[ -n "$f" ] || continue
		set -- "$@" "$f"
	done
	IFS=$oldifs
fi

json_escape() {
	printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g'
}

for f in "$@"; do
	"$kpac" verify --key "$pub" "$f"
	info=$("$kpac" info --human "$f")
	name=$(printf '%s\n' "$info" | sed -n 's/^Name: //p' | head -n 1)
	ver=$(printf '%s\n' "$info" | sed -n 's/^Version: //p' | head -n 1)
	summary=$(printf '%s\n' "$info" | sed -n 's/^Summary: //p' | head -n 1)
	if [ -z "$name" ] || [ -z "$ver" ] || [ -z "$summary" ]; then
		echo "kpac-publish: $f: missing identity" >&2
		exit 1
	fi
	# The identity section stores summary. description repeats it.
	# printf %s keeps a $ or backtick in the summary as data.
	printf '%s\n' \
		'{' \
		"  \"name\": \"$(json_escape "$name")\"," \
		"  \"version\": \"$(json_escape "$ver")\"," \
		"  \"category\": \"$(json_escape "$category")\"," \
		"  \"summary\": \"$(json_escape "$summary")\"," \
		"  \"description\": \"$(json_escape "$summary")\"" \
		'}' > "$f.json"
done

dest="$host:/opt/kansovcs/static/depot/$version/x86_64/"
for f in "$@"; do
	rsync -a "$f" "$f.json" "$dest"
done

ssh "$host" "sudo -u kansovcs bash -c 'cd /opt/kansovcs && set -a && source .env && set +a && PYTHONPATH=. .venv/bin/python deploy/depot_scan.py --os-version $version --arch x86_64'"
