#!/bin/sh
# Coldplug loads every module whose modules.alias pattern matches a device,
# once, including two drivers for one GCN id. A modprobe failure is reported
# and does not fail the program. The kernel fragment and the Mesa defconfig
# stay on the hardware-only set.
set -eu

BIN=${1:?coldplug binary}
ROOT=$(CDPATH= cd "$(dirname "$0")/../../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

fail() { echo "FAIL: $*" >&2; exit 1; }

FRAG=$ROOT/config/buildroot/board/kanso/qemu-x86_64/linux.fragment
DISP=$ROOT/config/buildroot/board/kanso/qemu-x86_64/linux-display.fragment
DEF=$ROOT/config/buildroot/configs/kanso_qemu_x86_64_defconfig
for line in \
	CONFIG_DRM_AMDGPU=m \
	CONFIG_DRM_AMDGPU_SI=y \
	CONFIG_DRM_AMDGPU_CIK=y \
	CONFIG_DRM_RADEON=m \
	CONFIG_DRM_I915=m \
	CONFIG_DRM_NOUVEAU=m \
	CONFIG_DRM_VIRTIO_GPU=m \
	CONFIG_DRM_BOCHS=m \
	CONFIG_DRM_SIMPLEDRM=y
do
	grep -q "^$line\$" "$FRAG" || fail "fragment missing $line"
done
if grep -q '^CONFIG_DRM_XE=' "$FRAG"; then
	fail "6.6.18 has no Xe driver; do not set CONFIG_DRM_XE"
fi
for line in \
	BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_RADEONSI=y \
	BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_R600=y \
	BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_IRIS=y \
	BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_CROCUS=y \
	BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_NOUVEAU=y \
	BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_VIRGL=y \
	BR2_PACKAGE_LINUX_FIRMWARE_AMDGPU=y \
	BR2_PACKAGE_LINUX_FIRMWARE_RADEON=y \
	BR2_PACKAGE_LINUX_FIRMWARE_I915=y
do
	grep -q "^$line\$" "$DEF" || fail "defconfig missing $line"
done
# A machine without a GL-capable GPU (QEMU without virgl) needs the
# software driver, or WebGL has no context and pages stall.
grep -q '^BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_SWRAST=y$' "$DEF" \
	|| fail "the software GL fallback is missing from the defconfig"
grep -q 'LINUX_FIRMWARE_DIRS += nvidia' "$ROOT/config/buildroot/external.mk" \
	|| fail "nouveau firmware directory is not added"
grep -q 'linux-display.fragment' "$DEF" || fail "defconfig missing linux-display.fragment"
grep -q 'linux-drivers.fragment' "$DEF" || fail "defconfig missing linux-drivers.fragment"
for line in \
	CONFIG_DRM_MGAG200=m \
	CONFIG_DRM_AST=m \
	CONFIG_DRM_GMA500=m \
	CONFIG_DRM_CIRRUS_QEMU=m \
	CONFIG_DRM_QXL=m \
	CONFIG_DRM_VMWGFX=m \
	CONFIG_DRM_VBOXVIDEO=m \
	CONFIG_DRM_HYPERV=m \
	CONFIG_DRM_UDL=m \
	CONFIG_DRM_GUD=m \
	CONFIG_DRM_GM12U320=m \
	CONFIG_FB_NVIDIA=m \
	CONFIG_FB_RIVA=m \
	CONFIG_FB_RADEON=m \
	CONFIG_FB_ATY128=m \
	CONFIG_FB_ATY=m \
	CONFIG_FB_MATROX=m \
	CONFIG_FB_SAVAGE=m \
	CONFIG_FB_S3=m \
	CONFIG_FB_SIS=m \
	CONFIG_FB_3DFX=m \
	CONFIG_FB_VIA=m \
	CONFIG_FB_CIRRUS=m \
	CONFIG_FB_UDL=m \
	CONFIG_FB_HYPERV=m
do
	grep -q "^$line\$" "$DISP" || fail "display fragment missing $line"
done
for banned in CONFIG_FB_VGA16 CONFIG_FB_UVESA CONFIG_FB_INTEL CONFIG_FB_I810 CONFIG_DRM_XE
do
	if grep -q "^$banned=" "$DISP"; then
		fail "display fragment sets $banned"
	fi
done

SYS=$TMP/sys
mkdir -p "$SYS/bus/pci/devices/0000:01:00.0"
mkdir -p "$SYS/bus/pci/devices/0000:00:02.0"
mkdir -p "$SYS/bus/pci/devices/0000:00:03.0"
mkdir -p "$SYS/bus/pci/devices/0000:03:00.0"
mkdir -p "$SYS/bus/usb/devices/1-1"
# A controller on Bluetooth has only a HID id.
mkdir -p "$SYS/bus/hid/devices/0005:045E:02E0.0001"
printf '%s\n' 'hid:b0005g0001v0000045Ep000002E0' \
	> "$SYS/bus/hid/devices/0005:045E:02E0.0001/modalias"
mkdir -p "$SYS/bus/acpi"
mkdir -p "$SYS/bus/platform/devices/x"
printf '%s\n' 'pci:v00001002d000067B0sv00001458sd0000228Bbc03sc00i00' \
	> "$SYS/bus/pci/devices/0000:01:00.0/modalias"
printf '%s\n' 'pci:v00008086d0000591Dsv00000000sd00000000bc03sc00i00' \
	> "$SYS/bus/pci/devices/0000:00:02.0/modalias"
printf '%s\n' 'pci:v00008086d0000591Dsv00000000sd00000000bc03sc00i00' \
	> "$SYS/bus/pci/devices/0000:00:03.0/modalias"
printf '%s\n' 'pci:v00001AF4d00001000sv00000000sd00000000bc02sc00i00' \
	> "$SYS/bus/pci/devices/0000:03:00.0/modalias"
printf '%s\n' 'usb:v046DpC52Bd0001dc00dsc00dp00ic03isc01ip02in00' \
	> "$SYS/bus/usb/devices/1-1/modalias"
printf '%s\n' 'char:broken' > "$SYS/bus/platform/devices/x/modalias"
printf '%s\n' '' > "$SYS/bus/pci/devices/0000:01:00.0/empty"
mkdir -p "$SYS/bus/pci/devices/0000:04:00.0"
: > "$SYS/bus/pci/devices/0000:04:00.0/modalias"

cat > "$TMP/modules.alias" <<'EOF'
# comment
alias pci:v00001002d000067B0sv*sd*bc*sc*i* amdgpu
alias pci:v00001002d000067B0sv*sd*bc*sc*i* radeon
alias pci:v00008086d0000591Dsv*sd*bc*sc*i* i915
alias pci:v00001AF4d00001050sv*sd*bc*sc*i* virtio-gpu
alias usb:v046DpC52B* usbhid
alias hid:b0005g*v0000045Ep* hid-microsoft
alias char:broken brokenmod
alias not-three-fields
EOF

cat > "$TMP/modprobe" <<'EOF'
#!/bin/sh
printf '%s\n' "$1" >> "$KANSO_MODPROBE_LOG"
if [ "$1" = "brokenmod" ]; then
	exit 1
fi
exit 0
EOF
chmod +x "$TMP/modprobe"

LOG=$TMP/log
: > "$LOG"
set +e
KANSO_SYSFS=$SYS \
KANSO_MODULES_ALIAS=$TMP/modules.alias \
KANSO_MODPROBE=$TMP/modprobe \
KANSO_MODPROBE_LOG=$LOG \
	"$BIN" > "$TMP/out" 2> "$TMP/err"
code=$?
set -e
[ "$code" -eq 0 ] || fail "coldplug exited $code"
grep -q '3 modules' "$TMP/out" || fail "expected 3 modules, got: $(cat "$TMP/out")"

got=$(sort "$LOG")
want=$(printf '%s\n' amdgpu i915 radeon | sort)
[ "$got" = "$want" ] || fail "modules were [$got] expected [$want]"

# The background pass takes every bus but PCI.
: > "$LOG"
KANSO_SYSFS=$SYS \
KANSO_MODULES_ALIAS=$TMP/modules.alias \
KANSO_MODPROBE=$TMP/modprobe \
KANSO_MODPROBE_LOG=$LOG \
	"$BIN" --walk-others > "$TMP/out" 2> "$TMP/err" || fail "other buses failed"
grep -q 'modprobe brokenmod failed' "$TMP/err" || fail "failure was not reported"
got=$(sort "$LOG")
want=$(printf '%s\n' brokenmod hid-microsoft usbhid | sort)
[ "$got" = "$want" ] || fail "other buses loaded [$got] expected [$want]"

# Second case: modules.dep classifies drm vs fbdev. KMS that binds wins.
# A KMS modprobe failure still loads the framebuffer driver.
SYS2=$TMP/sys2
mkdir -p "$SYS2/bus/pci/devices/0000:05:00.0"
mkdir -p "$SYS2/bus/pci/devices/0000:06:00.0"
mkdir -p "$SYS2/bus/pci/devices/0000:07:00.0"
mkdir -p "$SYS2/bus/pci/devices/0000:08:00.0"
mkdir -p "$SYS2/bus/pci/devices/0000:01:00.0"
mkdir -p "$SYS2/bus/pci/devices/0000:09:00.0"
mkdir -p "$SYS2/bus/pci/devices/0000:0b:00.0"
mkdir -p "$SYS2/bus/pci/devices/0000:0c:00.0"
printf '%s\n' 'pci:v0000102Bd00000520sv*sd*bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:05:00.0/modalias"
printf '%s\n' 'pci:v000010DEd00000115sv*sd*bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:06:00.0/modalias"
printf '%s\n' 'pci:v00001002d00005961sv*sd*bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:07:00.0/modalias"
printf '%s\n' 'pci:v00001002d000005245sv*sd*bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:08:00.0/modalias"
printf '%s\n' 'pci:v00001002d000067B0sv*sd*bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:01:00.0/modalias"
printf '%s\n' 'pci:v0000FFFFd00000001sv*sd*bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:09:00.0/modalias"
# Real Rage 128 id. amdgpu's class wildcard matches it and modprobe
# still exits 0; the driver does not claim the chip.
printf '%s\n' 'pci:v00001002d00005046sv00001AF4sd00001100bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:0b:00.0/modalias"
# Riva TNT. nouveau's class wildcard matches it and does not claim it.
printf '%s\n' 'pci:v000010DEd00000020sv00000000sd00000000bc03sc00i00' \
	> "$SYS2/bus/pci/devices/0000:0c:00.0/modalias"

cat > "$TMP/modules2.alias" <<'EOF'
alias pci:v0000102Bd00000520sv*sd*bc*sc*i* mgag200
alias pci:v0000102Bd00000520sv*sd*bc*sc*i* matroxfb
alias pci:v000010DEd00000115sv*sd*bc*sc*i* nouveau
alias pci:v000010DEd00000115sv*sd*bc*sc*i* nvidiafb
alias pci:v000010DEd00000115sv*sd*bc*sc*i* rivafb
alias pci:v00001002d00005961sv*sd*bc*sc*i* radeon
alias pci:v00001002d00005961sv*sd*bc*sc*i* radeonfb
alias pci:v00001002d000005245sv*sd*bc*sc*i* aty128fb
alias pci:v00001002d00005046sv*sd*bc*sc*i* aty128fb
alias pci:v00001002d*sv*sd*bc03sc00i00* amdgpu
alias pci:v00001002d000067B0sv*sd*bc*sc*i* amdgpu
alias pci:v00001002d000067B0sv*sd*bc*sc*i* radeon
alias pci:v00001002d000067B0sv*sd*bc*sc*i* radeonfb
alias pci:v000010DEd*sv*sd*bc03sc*i* nouveau
alias pci:v000010DEd00000020sv*sd*bc*sc*i* rivafb
alias pci:v0000FFFFd00000001sv*sd*bc*sc*i* brokenkms
alias pci:v0000FFFFd00000001sv*sd*bc*sc*i* fallbackfb
EOF

cat > "$TMP/modules2.dep" <<'EOF'
kernel/drivers/gpu/drm/mgag200/mgag200.ko:
kernel/drivers/video/fbdev/matrox/matroxfb.ko:
kernel/drivers/gpu/drm/nouveau/nouveau.ko:
kernel/drivers/video/fbdev/nvidia/nvidiafb.ko:
kernel/drivers/video/fbdev/riva/rivafb.ko:
kernel/drivers/gpu/drm/radeon/radeon.ko:
kernel/drivers/video/fbdev/aty/radeonfb.ko:
kernel/drivers/video/fbdev/aty/aty128fb.ko:
kernel/drivers/gpu/drm/amd/amdgpu/amdgpu.ko.xz:
kernel/drivers/gpu/drm/drm_kms_helper.ko: kernel/drivers/gpu/drm/drm.ko
kernel/drivers/gpu/drm/broken/brokenkms.ko:
kernel/drivers/video/fbdev/fallback/fallbackfb.ko:
EOF

cat > "$TMP/modprobe2" <<'EOF'
#!/bin/sh
# Stamp a sysfs driver link on every device this module would claim.
# The kernel does that during the first modprobe, for the whole bus,
# and only for a chip in the driver's id table. A wildcard modules.alias
# match is not a claim: amdgpu does not claim Rage 128 (1002:5046),
# nouveau does not claim Riva TNT (10de:0020).
printf '%s\n' "$1" >> "$KANSO_MODPROBE_LOG"
if [ "$1" = "brokenkms" ]; then
	exit 1
fi
if [ -z "${KANSO_SYSFS:-}" ]; then
	exit 0
fi
find "$KANSO_SYSFS" -name modalias 2>/dev/null | while IFS= read -r mf; do
	dev=$(dirname "$mf")
	alias=$(cat "$mf" 2>/dev/null || true)
	claim=0
	case "$1" in
	amdgpu)
		case "$alias" in
		*d000067B0*) claim=1 ;;
		esac
		;;
	radeon)
		case "$alias" in
		*d00005961*|*d000067B0*) claim=1 ;;
		esac
		;;
	mgag200)
		case "$alias" in
		*d00000520*) claim=1 ;;
		esac
		;;
	nouveau)
		case "$alias" in
		*d00000115*) claim=1 ;;
		esac
		;;
	esac
	if [ "$claim" -eq 1 ]; then
		mkdir -p "$KANSO_SYSFS/.bound/$1"
		ln -sfn "$KANSO_SYSFS/.bound/$1" "$dev/driver"
	fi
done
exit 0
EOF
chmod +x "$TMP/modprobe2"

LOG2=$TMP/log2
: > "$LOG2"
set +e
KANSO_SYSFS=$SYS2 \
KANSO_MODULES_ALIAS=$TMP/modules2.alias \
KANSO_MODULES_DEP=$TMP/modules2.dep \
KANSO_MODPROBE=$TMP/modprobe2 \
KANSO_MODPROBE_LOG=$LOG2 \
	"$BIN" > "$TMP/out2" 2> "$TMP/err2"
code=$?
set -e
[ "$code" -eq 0 ] || fail "display coldplug exited $code"
grep -q 'modprobe brokenkms failed' "$TMP/err2" || fail "kms failure was not reported"
grep -q '8 modules' "$TMP/out2" || fail "expected 8 modules, got: $(cat "$TMP/out2")"
got=$(sort "$LOG2")
want=$(printf '%s\n' amdgpu aty128fb brokenkms fallbackfb mgag200 nouveau radeon rivafb | sort)
[ "$got" = "$want" ] || fail "display modules were [$got] expected [$want]"
for skipped in matroxfb nvidiafb radeonfb
do
	if grep -qx "$skipped" "$LOG2"; then
		fail "$skipped loaded beside a bound kms driver"
	fi
done
[ -e "$SYS2/bus/pci/devices/0000:01:00.0/driver" ] || fail "hawaii has no driver link"
[ -e "$SYS2/bus/pci/devices/0000:05:00.0/driver" ] || fail "g200 has no driver link"
[ -e "$SYS2/bus/pci/devices/0000:06:00.0/driver" ] || fail "geforce has no driver link"
[ -e "$SYS2/bus/pci/devices/0000:07:00.0/driver" ] || fail "radeon 9200 has no driver link"
if [ -e "$SYS2/bus/pci/devices/0000:0b:00.0/driver" ]; then
	fail "rage 128 was claimed by a drm driver"
fi
if [ -e "$SYS2/bus/pci/devices/0000:0c:00.0/driver" ]; then
	fail "riva tnt was claimed by nouveau"
fi
if [ -e "$SYS2/bus/pci/devices/0000:08:00.0/driver" ]; then
	fail "rage fixture was claimed by a drm driver"
fi

# Third case: a card that only matches nvidiafb still gets it, even though
# nvidiafb is classified as fbdev. KMS is not globally blacklisted.
SYS3=$TMP/sys3
mkdir -p "$SYS3/bus/pci/devices/0000:0a:00.0"
printf '%s\n' 'pci:v000010DEd00000028sv*sd*bc03sc00i00' \
	> "$SYS3/bus/pci/devices/0000:0a:00.0/modalias"
cat > "$TMP/modules3.alias" <<'EOF'
alias pci:v000010DEd00000028sv*sd*bc*sc*i* nvidiafb
EOF
LOG3=$TMP/log3
: > "$LOG3"
set +e
KANSO_SYSFS=$SYS3 \
KANSO_MODULES_ALIAS=$TMP/modules3.alias \
KANSO_MODULES_DEP=$TMP/modules2.dep \
KANSO_MODPROBE=$TMP/modprobe2 \
KANSO_MODPROBE_LOG=$LOG3 \
	"$BIN" > "$TMP/out3" 2> "$TMP/err3"
code=$?
set -e
[ "$code" -eq 0 ] || fail "fb-only coldplug exited $code"
grep -qx nvidiafb "$LOG3" || fail "fb-only nvidiafb was not loaded"
grep -q '1 modules' "$TMP/out3" || fail "expected 1 module, got: $(cat "$TMP/out3")"

echo "PASS: coldplug"
