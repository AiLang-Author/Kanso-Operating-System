#!/bin/sh
# Build a Kanso image to test or ship. This is the one procedure for it.
#
# usage: scripts/kanso-release.sh <name>      e.g. Kanso-V1-Beta-R3
#
# - Builds the committed HEAD, never the working tree. Kanso's source is a
#   detached worktree at HEAD, so uncommitted work in a shared tree stays
#   out. config/ and the release scripts come from
#   this checkout and must match HEAD.
# - HEAD must be on origin/main.
# - No SSH key in the image.
# - Iceweasel's and Mail Hound's engines come from the signed store
#   packages (scripts/kanso-image-kpacs.sh); the build stops without them.
# - Rebuilds Kanso, GRUB and the images from scratch stamps.
# - Writes the commit into os-release as BUILD_ID and checks that the
#   image carries it.
# - Writes <name>.iso, <name>-usb.img.xz, COMMIT and SHA256SUMS to
#   ~/kanso-release/<name>/.
# Dev builds stay on kanso-dev.sh and run-qemu.sh.
# Env: KANSO_BR_OUT (default ~/kanso-br), KANSO_RELEASE_DIR (default
# ~/kanso-release), KPAC (a host kpac; default kpac on PATH, then this
# checkout's build/).
set -eu

die() { echo "kanso-release: $*" >&2; exit 1; }

[ "$#" -eq 1 ] || { echo "usage: $0 <name>" >&2; exit 2; }
name=$1
case "$name" in ""|-*|*[!A-Za-z0-9._-]*) die "bad name: $name" ;; esac

ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${KANSO_BR_OUT:-$HOME/kanso-br}
DEST=${KANSO_RELEASE_DIR:-$HOME/kanso-release}/$name
IMAGES=$OUT/images
[ ! -e "$DEST" ] || die "$DEST exists"

commit=$(git -C "$ROOT" rev-parse HEAD)
short=$(git -C "$ROOT" rev-parse --short=12 HEAD)
# The image's Kanso comes from the worktree. These come from this checkout.
from_here="config scripts/kanso-release.sh scripts/kanso-buildroot.sh
	scripts/kanso-release-check.sh scripts/kanso-release-check.py"
# shellcheck disable=SC2086
[ -z "$(git -C "$ROOT" status --porcelain -- $from_here)" ] \
	|| die "uncommitted or untracked files in: $from_here"
git -C "$ROOT" fetch -q origin main
git -C "$ROOT" merge-base --is-ancestor "$commit" origin/main \
	|| die "HEAD $short is not on origin/main; push it first"

SRC=$HOME/kanso-wt/release-src
[ ! -e "$SRC" ] || die "$SRC exists from an earlier run; remove it with git worktree remove"
touch "$OUT/local.mk"
cp "$OUT/local.mk" "$OUT/local.mk.release-save"
cleanup() {
	mv -f "$OUT/local.mk.release-save" "$OUT/local.mk"
	git -C "$ROOT" worktree remove --force "$SRC" 2>/dev/null || true
}
trap cleanup EXIT
# sh runs the EXIT trap on exit, not when a signal ends it.
trap 'exit 130' INT TERM HUP
git -C "$ROOT" worktree add -q --detach "$SRC" "$commit"
# The kits build Haiku's sources from this submodule. The Linux one is
# not built (kanso.mk leaves it out).
git -C "$SRC" submodule update -q --init src/haiku-upstream

# Iceweasel's and Mail Hound's engines are the signed store packages. The
# package list and the public key come from the commit being built.
if [ -z "${KPAC:-}" ]; then
	KPAC=$(command -v kpac || echo "$ROOT/build/src/kanso/tools/kpac/kpac")
fi
export KPAC
ENGINES=$OUT/image-kpacs/engines.txt
"$SRC/scripts/kanso-image-kpacs.sh" "$OUT/image-kpacs" >"$ENGINES.part" \
	|| die "the signed Iceweasel and Mail Hound packages could not be fetched"
mv "$ENGINES.part" "$ENGINES"
cat "$ENGINES"

start=$(date +%s)
echo "kanso-release: building $name from $short"
KANSO_OVERRIDE_SRCDIR=$SRC \
KANSO_SSH_PUBKEY=/nonexistent/no-key.pub \
KANSO_BUILD_ID=$short \
KANSO_IMAGE_ENGINES=$ENGINES \
KANSO_REQUIRE_ENGINES=1 \
	"$ROOT/scripts/kanso-buildroot.sh" usb

# Each check is on what ships, not on what the build said.
[ "$(stat -c %Y "$OUT/build/kanso-custom/.stamp_built")" -ge "$start" ] \
	|| die "Kanso was not rebuilt"
for f in "$IMAGES/kanso-live.iso" "$IMAGES/kanso-usb.img" "$IMAGES/rootfs.squashfs"; do
	[ "$(stat -c %Y "$f")" -ge "$start" ] || die "$f is older than this build"
done
unsquashfs -cat "$IMAGES/rootfs.squashfs" usr/lib/os-release \
	| grep -qx "BUILD_ID=$short" || die "the image does not carry BUILD_ID=$short"
for f in usr/lib/iceweasel/libxul.so usr/lib/mailhound/libxul.so \
	usr/lib/libfontconfig.so.1 usr/lib/libglib-2.0.so.0 usr/lib/libgobject-2.0.so.0 \
	usr/bin/searxng usr/lib/kanso/kanso-searxng \
	usr/bin/FirstNight usr/share/kanso/FirstNight/note.x \
	usr/share/kanso/FirstNight/preview/song.mp3
do
	unsquashfs -lls "$IMAGES/rootfs.squashfs" "$f" | grep -q "squashfs-root/$f" \
		|| die "the image has no /$f"
done
# Boot command line (kanso.dev), root password, SSH key, Dropbear, image-kind.
"$ROOT/scripts/kanso-release-check.sh" "$IMAGES/kanso-usb.img" \
	|| die "kanso-release-check refused kanso-usb.img"
"$ROOT/scripts/kanso-release-check.sh" "$IMAGES/kanso-live.iso" \
	|| die "kanso-release-check refused kanso-live.iso"

mkdir -p "$DEST"
cp "$IMAGES/kanso-live.iso" "$DEST/$name.iso"
xz -T0 -c "$IMAGES/kanso-usb.img" >"$DEST/$name-usb.img.xz"
echo "$commit" >"$DEST/COMMIT"
(cd "$DEST" && sha256sum "$name.iso" "$name-usb.img.xz" COMMIT >SHA256SUMS)
echo "kanso-release: $name ($short) in $DEST"
ls -l "$DEST"
