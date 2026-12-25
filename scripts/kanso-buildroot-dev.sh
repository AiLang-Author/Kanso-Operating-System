#!/bin/sh
# Build the Kanso development image. Separate output directory from the
# lean image at ~/kanso-br. Never writes the shared defconfig.
#
# usage: scripts/kanso-buildroot-dev.sh [make targets...]
#   no args                 configure (first time), rebuild Kanso, build everything
#   kanso-gcc-rebuild all   rebuild one package and refresh the image
# Env:
#   BUILDROOT_DIR       default ~/buildroot
#   KANSO_BR_DEV        default ~/kanso-br-dev
#   KANSO_APP_STORE_DIR default ~/Kanso-App-Store
#   KANSO_DEV_RECONFIG=1  merge the fragment again
# savedefconfig is refused: it would overwrite the lean defconfig.
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BR=${BUILDROOT_DIR:-$HOME/buildroot}
OUT=${KANSO_BR_DEV:-$HOME/kanso-br-dev}
DEFCONFIG=kanso_qemu_x86_64_defconfig
FRAGMENT=$ROOT/config/buildroot/configs/kanso_dev.fragment
# The compiler and SDK recipes are in the App Store checkout.
SDK=${KANSO_APP_STORE_DIR:-$HOME/Kanso-App-Store}/Development-Engineering/kanso-sdk/buildroot
if [ ! -f "$SDK/external.desc" ]; then
	echo "kanso-buildroot-dev: $SDK is missing. Set KANSO_APP_STORE_DIR." >&2
	exit 1
fi

# The host has CMake 4.x, which rejects packages declaring a minimum below 3.5.
export CMAKE_POLICY_VERSION_MINIMUM=3.5

if [ "${1:-}" = savedefconfig ]; then
	echo "refusing savedefconfig; it would overwrite the lean defconfig" >&2
	exit 1
fi

run() {
	make -C "$BR" BR2_EXTERNAL="$ROOT/config/buildroot:$SDK" O="$OUT" "$@"
}

mkdir -p "$OUT"
if [ ! -f "$OUT/.config" ] || [ "${KANSO_DEV_RECONFIG:-0}" = 1 ]; then
	run "$DEFCONFIG"
	"$BR/support/kconfig/merge_config.sh" -m -O "$OUT" \
		"$OUT/.config" "$FRAGMENT"
	run olddefconfig
fi

if [ "$#" -eq 0 ]; then
	# Buildroot keeps the Kanso package's stamps: rebuild it from the checkout.
	run kanso-rebuild
	run
else
	run "$@"
fi
