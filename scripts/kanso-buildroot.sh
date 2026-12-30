#!/bin/sh
# Build the Kanso QEMU image with the shared ~/buildroot checkout, out of tree.
#
# usage: scripts/kanso-buildroot.sh [make targets...]
#   no args               configure (first time), rebuild Kanso from the
#                         checkout, and build everything
#   usb                   merge the defconfig into the existing out .config,
#                         rebuild GRUB, and build images/kanso-usb.img
#                         and images/kanso-live.iso. One config, both files.
#   kanso-rebuild all     rebuild Kanso from the checkout and refresh the image
#   menuconfig            change options (then savedefconfig to write them back)
#   savedefconfig         write the config back to config/buildroot/configs/
# KANSO_OVERRIDE_SRCDIR, when set, is written to the out local.mk so the
# image builds that checkout. The script does not otherwise touch local.mk.
# Env: BUILDROOT_DIR (default ~/buildroot), KANSO_BR_OUT (default ~/kanso-br)
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BR=${BUILDROOT_DIR:-$HOME/buildroot}
OUT=${KANSO_BR_OUT:-$HOME/kanso-br}
DEFCONFIG=kanso_qemu_x86_64_defconfig

# The host has CMake 4.x, which rejects packages declaring a minimum below 3.5
# (e.g. host-hiredis, pulled in by ccache). Buildroot 2024.02 predates that.
export CMAKE_POLICY_VERSION_MINIMUM=3.5

run() {
	make -C "$BR" BR2_EXTERNAL="$ROOT/config/buildroot" O="$OUT" "$@"
}

if [ ! -f "$OUT/.config" ]; then
	run "$DEFCONFIG"
fi

if [ -n "${KANSO_OVERRIDE_SRCDIR:-}" ]; then
	printf 'KANSO_OVERRIDE_SRCDIR = %s\n' "$KANSO_OVERRIDE_SRCDIR" >"$OUT/local.mk"
fi

if [ "${1:-}" = usb ]; then
	# Merge onto the existing out .config. Do not run the defconfig target:
	# that would drop options that are only in the out tree.
	CONFIG_=BR2_ KCONFIG_CONFIG="$OUT/.config" \
		"$BR/support/kconfig/merge_config.sh" -m -O "$OUT" \
		"$OUT/.config" "$ROOT/config/buildroot/configs/$DEFCONFIG"
	run olddefconfig
	# i386-pc is a second configure directory. grub2-rebuild does not
	# create it. util-linux selects sfdisk at configure time.
	# kanso-reconfigure drops the rsync stamp, so the worktree sources
	# (new boot script, framebuffer picker) replace the Dec 7 tree.
	run grub2-reconfigure
	run util-linux-reconfigure
	run kanso-reconfigure
	# Buildroot does not see a change to a kernel fragment or to the firmware
	# list, and would ship the last ones it built. The sums are kept only
	# after a build that worked. Firmware first: the kernel links some in.
	firmware_sum=$(cat "$ROOT/config/buildroot/external.mk" "$ROOT/config/buildroot/configs/$DEFCONFIG" \
		| grep -E 'FIRMWARE|^	' | sha256sum)
	kernel_sum=$( { cat "$ROOT"/config/buildroot/board/kanso/*/linux*.fragment
		grep LINUX_KERNEL "$ROOT/config/buildroot/configs/$DEFCONFIG"
		echo "$firmware_sum"; } | sha256sum)
	if [ "$firmware_sum" != "$(cat "$OUT/.kanso-firmware-sum" 2>/dev/null)" ]; then
		run linux-firmware-rebuild
	fi
	if [ "$kernel_sum" != "$(cat "$OUT/.kanso-kernel-sum" 2>/dev/null)" ]; then
		run linux-reconfigure
	fi
	run
	echo "$firmware_sum" >"$OUT/.kanso-firmware-sum"
	echo "$kernel_sum" >"$OUT/.kanso-kernel-sum"
	exit 0
fi

if [ "$#" -eq 0 ]; then
	# Buildroot keeps the Kanso package's stamps, so a plain make ships
	# the last Kanso it built. Re-sync the checkout and rebuild it.
	run kanso-rebuild
	run
elif [ "$1" = savedefconfig ]; then
	run savedefconfig BR2_DEFCONFIG="$ROOT/config/buildroot/configs/$DEFCONFIG"
else
	run "$@"
fi
