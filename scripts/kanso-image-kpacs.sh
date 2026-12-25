#!/bin/sh
# Fetch the signed store packages the image ships, check them, and unpack
# them for kanso-stage.sh.
#
# usage: scripts/kanso-image-kpacs.sh <work dir>
#
# The list is src/kanso/data/image-kpacs, one package name per line. For each
# name this script
# - reads the current version, file name and SHA-256 from the depot catalog,
# - downloads the file (a copy already in <work dir> with that SHA-256 is
#   used again),
# - checks the SHA-256 and the kanso-packages-2026 signature, with the public
#   key from this tree,
# - unpacks it into <work dir>/<name>/root.
# It prints one line per package for kanso-stage.sh to read:
#   <name> <version> <unpacked root>
# Any failure stops the script with a non-zero exit. A release never ships
# an engine that is missing or unsigned.
#
# Env: KPAC (default: kpac on PATH), KANSO_DEPOT_URL (default
# https://kansoos.com), KANSO_OS_VERSION (default 2026.4).
set -eu

die() { echo "kanso-image-kpacs: $*" >&2; exit 1; }

[ "$#" -eq 1 ] || { echo "usage: $0 <work dir>" >&2; exit 2; }
WORK=$1
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LIST=$ROOT/src/kanso/data/image-kpacs
PUB=$ROOT/config/buildroot/board/kanso/qemu-x86_64/rootfs_overlay/usr/share/kanso/keys/kanso-packages-2026.pub
DEPOT=${KANSO_DEPOT_URL:-https://kansoos.com}
OSV=${KANSO_OS_VERSION:-2026.4}
KPAC=${KPAC:-$(command -v kpac || true)}
# The depot answers kpac's user agent. A generic one is refused.
AGENT=Kanso-Depot-kpac

[ -f "$LIST" ] || die "no package list at $LIST"
[ -f "$PUB" ] || die "no public key at $PUB"
[ -n "$KPAC" ] && [ -x "$KPAC" ] || die "no kpac binary; set KPAC=<path to kpac>"
mkdir -p "$WORK"

catalog=$WORK/catalog.json
curl -sSf -A "$AGENT" -o "$catalog" \
	"$DEPOT/api/depot/v1/packages?os_version=$OSV&arch=x86_64" \
	|| die "could not read the depot catalog from $DEPOT"

grep -vE '^[[:space:]]*(#|$)' "$LIST" | while read -r name; do
	line=$(python3 -I - "$catalog" "$name" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))
rows = [p for p in data.get("packages", []) if p.get("name") == sys.argv[2]]
if len(rows) != 1:
    sys.exit(1)
p = rows[0]
print(p["version"], p["filename"], p["sha256"])
PY
	) || die "$name is not in the $OSV catalog once"
	set -- $line
	version=$1 file=$2 sum=$3
	case "$file" in */*|.*|"") die "$name: bad file name $file" ;; esac
	kp=$WORK/$file
	if [ ! -f "$kp" ] || ! echo "$sum  $kp" | sha256sum -c --status; then
		rm -f "$kp"
		curl -sSf -A "$AGENT" -o "$kp.part" \
			"$DEPOT/depot/files/$OSV/x86_64/$file" \
			|| die "could not download $file"
		mv "$kp.part" "$kp"
	fi
	echo "$sum  $kp" | sha256sum -c --status \
		|| die "$file does not match the catalog's SHA-256"
	"$KPAC" verify --key "$PUB" "$kp" 2>&1 | grep -q '^signed by kanso-packages-2026: ok$' \
		|| die "$file is not signed with kanso-packages-2026"
	dest=$WORK/$name/root
	rm -rf "$WORK/$name"
	mkdir -p "$dest"
	"$KPAC" extract --dest "$dest" "$kp" >/dev/null || die "could not unpack $file"
	echo "$name $version $dest"
done
