#!/bin/sh
# Boot the Kanso dev image in QEMU.
#
# usage: run-qemu.sh [--headless] [--tablet] [--usb]
#                    [--ssh-port N] [--monitor SOCK] [--qmp SOCK]
#                    [--rootfs FILE] [--extra-drive FILE] [--cdrom FILE]
#                    [--audio WAV]  (--port N is an alias of --ssh-port)
#                    [--cpu NAME] [--tcg] [--memory SIZE] [--smp N]
#                    [images_dir]
#   images_dir     default: $KANSO_BR_OUT/images or ~/kanso-br/images
#   --headless     no window; use serial + SSH (tests only)
#   --tablet       absolute pointer (usb-tablet) instead of a relative virtio mouse
#   --usb          qemu-xhci,id=xhci so a test can device_add usb-storage
#   --ssh-port N   hostfwd SSH port (default 2223)
#   --monitor SOCK monitor socket (default /tmp/kanso-qemu-monitor.sock).
#                  Headless always has one; a window only with this flag.
#   --qmp SOCK     extra QMP socket. Omitted unless this flag is set.
#   --rootfs FILE  root disk instead of images/rootfs.ext4
#   --extra-drive  another virtio raw disk. Repeatable. Not added by default.
#   --cdrom FILE   ide-cd. Not added by default.
#   --audio WAV    exclusive ALSA capture to this wav. Adds intel-hda and
#                  hda-duplex with a wav audiodev. Omitted, the machine has
#                  no sound device and the host mixer is left alone.
#   --cpu NAME     QEMU -cpu model. With KVM this is passed through.
#   --tcg          software emulation, no KVM. Required for a CPU the
#                  host cannot virtualize (the Phenom model needs SSE4a,
#                  which this host's KVM CPU does not have).
#   --memory SIZE  -m argument (default 2G)
#   --smp N        -smp argument (default 4)
# With none of --cpu, --tcg, --memory, or --smp, the command line matches
# the shared guest: KVM and -cpu host when /dev/kvm is writable, 2G, 4 cpus.
#
# With none of the test-disk flags, the command line is the shared guest:
# root on vda, SSH on 2223, and the headless monitor at the path above.
#
# PC image (the way a machine boots: no -kernel, no virtio):
#   run-qemu.sh --pc [--firmware uefi|bios] [--bus usb|ahci|nvme]
#               [--nic e1000e|igb] [--port N] [--monitor SOCK]
#               [--serial-log FILE] [--extra-disk FILE]
#               [--cpu MODEL] [--vars FILE] [--vars-keep] [images_dir]
#   Default port is 2272. The dev loop on 2223 is unchanged.
#   UEFI loads the kernel EFI stub. BIOS loads a hidden GRUB core.
#   The kernel command line is built into the kernel. It is not -append.
#
# Serial console: this terminal (Ctrl-A X quits QEMU).
# Graphics: QEMU's std VGA. bochs is a module, so /dev/fb0 appears when
#   Init coldplug loads it, before app_server. Headless keeps the device
#   and a monitor socket (screendump).
# SSH: ssh -p 2223 root@127.0.0.1   (2222 belonged to the old Kanso guest)
#
# DEV MODE: kanso.dev on the append line below. With it, kanso-home-setup
# links agent state (.claude, .grok, .local/bin, ...) from /users/<name>
# into ext4 /data/users/<name>, which BYPASSES FILETREE. Firmware boots
# (run-firmware.sh, real PCs) use the built-in command line: no kanso.dev.
#
# PID 1 is /sbin/init (the AOS Init fork). There is no init= on the append
# line below, so the kernel uses that default. To skip it and get a shell
# instead, add init=/bin/sh to -append. /bin/sh is BusyBox. Do not set
# CONFIG_CMDLINE_OVERRIDE; that would make the escape hatch impossible.
set -e

HEADLESS=0
TABLET=0
USB=0
PC=0
SSH_PORT=2223
PORT_SET=0
MONITOR=/tmp/kanso-qemu-monitor.sock
MON_SET=0
QMP=""
ROOTFS=""
EXTRA_DRIVES=""
CDROM=""
IMAGES=""
AUDIO=""
FIRMWARE=uefi
BUS=usb
NIC=e1000e
SERIAL_LOG=""
EXTRA_DISK=""
CPU=""
VARS_FILE=""
VARS_KEEP=0
TCG=0
MEM=2G
SMP=4
while [ $# -gt 0 ]; do
	case "$1" in
		--headless) HEADLESS=1 ;;
		--tablet) TABLET=1 ;;
		--usb) USB=1 ;;
		--pc) PC=1 ;;
		--ssh-port) SSH_PORT=$2; PORT_SET=1; shift ;;
		--port) SSH_PORT=$2; PORT_SET=1; shift ;;
		--monitor) MONITOR=$2; MON_SET=1; shift ;;
		--qmp) QMP=$2; shift ;;
		--rootfs) ROOTFS=$2; shift ;;
		--extra-drive) EXTRA_DRIVES="$EXTRA_DRIVES -drive file=$2,format=raw,if=virtio"; shift ;;
		--cdrom) CDROM=$2; shift ;;
		--audio) AUDIO=$2; shift ;;
		--firmware) FIRMWARE=$2; shift ;;
		--bus) BUS=$2; shift ;;
		--nic) NIC=$2; shift ;;
		--serial-log) SERIAL_LOG=$2; shift ;;
		--extra-disk) EXTRA_DISK=$2; shift ;;
		--cpu) CPU=$2; shift ;;
		--vars) VARS_FILE=$2; shift ;;
		--vars-keep) VARS_KEEP=1 ;;
		--tcg) TCG=1 ;;
		--memory) MEM=$2; shift ;;
		--smp) SMP=$2; shift ;;
		*) IMAGES=$1 ;;
	esac
	shift
done
[ -n "$IMAGES" ] || IMAGES="${KANSO_BR_OUT:-$HOME/kanso-br}/images"

if [ "$PC" -eq 1 ] && [ "$PORT_SET" -eq 0 ]; then
	SSH_PORT=2272
fi
if [ "$PC" -eq 1 ] && [ "$MON_SET" -eq 0 ]; then
	MONITOR=/tmp/kanso-hw-monitor.sock
fi

# --tcg: software emulation, for a CPU the host's KVM can't present.
if [ "$TCG" -eq 1 ]; then
	ACCEL="-cpu ${CPU:-qemu64}"
elif [ -n "$CPU" ] && [ -w /dev/kvm ]; then
	ACCEL="-enable-kvm -cpu $CPU"
elif [ -w /dev/kvm ]; then
	ACCEL="-enable-kvm -cpu host"
elif [ -n "$CPU" ]; then
	ACCEL="-cpu $CPU"
else
	ACCEL=""
fi

if [ "$PC" -eq 1 ]; then
	IMG="$IMAGES/kanso-usb.img"
	[ -f "$IMG" ] || { echo "missing $IMG; build first: scripts/kanso-buildroot.sh usb" >&2; exit 1; }
	[ -b "$IMG" ] && { echo "refusing block device $IMG" >&2; exit 1; }
	if [ -n "$EXTRA_DISK" ]; then
		[ -f "$EXTRA_DISK" ] || { echo "missing extra disk $EXTRA_DISK" >&2; exit 1; }
		[ -b "$EXTRA_DISK" ] && { echo "refusing block device $EXTRA_DISK" >&2; exit 1; }
	fi
	case $FIRMWARE in
		uefi)
			CODE=/usr/share/OVMF/OVMF_CODE_4M.fd
			VARS_SRC=/usr/share/OVMF/OVMF_VARS_4M.fd
			[ -f "$CODE" ] && [ -f "$VARS_SRC" ] || { echo "OVMF firmware missing" >&2; exit 1; }
			if [ -n "$VARS_FILE" ]; then
				VARS=$VARS_FILE
			else
				VARS=/tmp/kanso-hw-vars-$SSH_PORT.fd
			fi
			if [ "$VARS_KEEP" -eq 1 ] && [ -f "$VARS" ]; then
				:
			else
				cp "$VARS_SRC" "$VARS"
			fi
			FW="-drive if=pflash,format=raw,readonly=on,file=$CODE -drive if=pflash,format=raw,file=$VARS"
			;;
		bios) FW="" ;;
		*) echo "firmware must be uefi or bios" >&2; exit 1 ;;
	esac
	case $NIC in
		e1000e|igb) ;;
		*) echo "nic must be e1000e or igb" >&2; exit 1 ;;
	esac
	case $BUS in
		usb)
			DISK="-device qemu-xhci,id=xhci -drive if=none,id=disk,format=raw,file=$IMG -device usb-storage,bus=xhci.0,drive=disk"
			;;
		ahci)
			DISK="-device ich9-ahci,id=ahci -drive if=none,id=disk,format=raw,file=$IMG -device ide-hd,bus=ahci.0,drive=disk"
			;;
		nvme)
			DISK="-drive if=none,id=nvme0,format=raw,file=$IMG -device nvme,serial=kanso,drive=nvme0"
			;;
		*) echo "bus must be usb, ahci, or nvme" >&2; exit 1 ;;
	esac
	if [ -n "$EXTRA_DISK" ]; then
		# Second scratch disk. Not virtio. The installer names it.
		DISK="$DISK -drive if=none,id=extra,format=raw,file=$EXTRA_DISK"
		if [ "$BUS" = "ahci" ]; then
			DISK="$DISK -device ide-hd,bus=ahci.1,drive=extra"
		elif [ "$BUS" = "nvme" ]; then
			DISK="$DISK -device nvme,serial=extra,drive=extra"
		else
			DISK="$DISK -device ich9-ahci,id=ahci -device ide-hd,bus=ahci.0,drive=extra"
		fi
	fi
	if [ -n "$SERIAL_LOG" ]; then
		SER="-serial file:$SERIAL_LOG"
	else
		SER="-serial stdio"
	fi
	rm -f "$MONITOR"
	# shellcheck disable=SC2086
	exec qemu-system-x86_64 $ACCEL \
		-m 2G -smp 2 \
		$FW \
		$DISK \
		-vga std -display none \
		-monitor "unix:$MONITOR,server,nowait" \
		-netdev user,id=net0,hostfwd=tcp:127.0.0.1:$SSH_PORT-:22 \
		-device "$NIC,netdev=net0" \
		$SER
fi

KERNEL="$IMAGES/bzImage"
[ -n "$ROOTFS" ] || ROOTFS="$IMAGES/rootfs.ext4"
for f in "$KERNEL" "$ROOTFS"; do
	[ -f "$f" ] || { echo "missing $f; build first: scripts/kanso-buildroot.sh" >&2; exit 1; }
done

# The image is built at 2G, which store installs and dev pushes fill.
# Grow the guest disk before boot. KANSO_QEMU_DISK sets the size.
DISK_SIZE=${KANSO_QEMU_DISK:-8G}
want=$(numfmt --from=iec "$DISK_SIZE")
if [ "$(stat -c %s "$ROOTFS")" -lt "$want" ]; then
	echo "run-qemu: growing $ROOTFS to $DISK_SIZE"
	truncate -s "$DISK_SIZE" "$ROOTFS"
	/usr/sbin/e2fsck -fy "$ROOTFS" >/dev/null || [ $? -le 1 ]
	/usr/sbin/resize2fs "$ROOTFS" >/dev/null
fi

if [ "$HEADLESS" -eq 1 ]; then
	# No host window. The VGA stays so app_server can take /dev/fb0,
	# and the monitor socket is how a test takes a screendump.
	DISPLAY_OPTS="-display none -device VGA,vgamem_mb=32 -monitor unix:${MONITOR},server,nowait"
else
	DISPLAY_OPTS="-device VGA,vgamem_mb=32 -display gtk"
	# A window with --monitor given: also open the monitor socket, so a
	# test can take screendumps of the guest someone is watching.
	if [ "${MON_SET:-0}" -eq 1 ]; then
		DISPLAY_OPTS="$DISPLAY_OPTS -monitor unix:${MONITOR},server,nowait"
	fi
fi

# --tablet alone stays the shared-guest pointer. --usb adds a named
# controller. Both together share that one controller.
if [ "$TABLET" -eq 1 ] && [ "$USB" -eq 1 ]; then
	POINTER="-device qemu-xhci,id=xhci -device usb-tablet"
elif [ "$TABLET" -eq 1 ]; then
	POINTER="-device qemu-xhci -device usb-tablet"
elif [ "$USB" -eq 1 ]; then
	POINTER="-device qemu-xhci,id=xhci -device virtio-mouse-pci"
else
	POINTER="-device virtio-mouse-pci"
fi

CD_OPTS=""
if [ -n "$CDROM" ]; then
	CD_OPTS="-drive file=$CDROM,media=cdrom,if=none,id=cd0 -device ide-cd,drive=cd0,id=cd0"
fi
QMP_OPTS=""
if [ -n "$QMP" ]; then
	QMP_OPTS="-qmp unix:${QMP},server,nowait"
fi
AUDIO_OPTS=""
if [ -n "$AUDIO" ]; then
	# 48 kHz stereo s16 matches the period media_tone writes. The wav
	# header is patched when QEMU exits.
	AUDIO_OPTS="-audiodev wav,id=snd0,path=${AUDIO},out.frequency=48000,out.channels=2,out.format=s16 -device intel-hda,id=hda0 -device hda-duplex,bus=hda0.0,audiodev=snd0"
fi

# shellcheck disable=SC2086
exec qemu-system-x86_64 $ACCEL \
	-m "$MEM" -smp "$SMP" \
	-kernel "$KERNEL" \
	-drive file="$ROOTFS",format=raw,if=virtio \
	$EXTRA_DRIVES \
	-append "root=/dev/vda rw kanso.dev console=ttyS0,115200 quiet loglevel=0 vt.global_cursor_default=0 amdgpu.si_support=1 amdgpu.cik_support=1 radeon.si_support=0 radeon.cik_support=0" \
	-global PIIX4_PM.disable_s3=0 -global PIIX4_PM.disable_s4=0 \
	$DISPLAY_OPTS \
	-device virtio-keyboard-pci $POINTER \
	$CD_OPTS \
	$AUDIO_OPTS \
	-nic user,model=virtio-net-pci,hostfwd=tcp:127.0.0.1:${SSH_PORT}-:22 \
	-serial mon:stdio \
	$QMP_OPTS
