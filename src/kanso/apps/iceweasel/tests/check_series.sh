#!/bin/sh
# The applied series is the UI shim. The Kanso OS workarounds stay on disk
# and are not applied.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
fail() { echo "FAIL: $*" >&2; exit 1; }

grep -q '0001-kanso-widget.patch' "$ROOT/patches/series"
grep -q '0002-linux-toolkit.patch' "$ROOT/patches/series"
grep -q '0003-wheel-fraction.patch' "$ROOT/patches/series"
grep -q '0004-wheel-ticks.patch' "$ROOT/patches/series"
grep -q '^+.*mWheelTicksY(aWheelEvent.mWheelTicksY)' \
	"$ROOT/patches/0004-wheel-ticks.patch"
if grep -q '^+.*mWheelTicksY(aWheelEvent.mWheelTicksX)' \
	"$ROOT/patches/0004-wheel-ticks.patch"; then
	fail "vertical wheel ticks still copy the horizontal delta"
fi
grep -q 'mIsNoLineOrPageDelta' "$ROOT/patches/0003-wheel-fraction.patch"
test -f "$ROOT/patches/0001-kanso-widget.patch"
test -f "$ROOT/patches/0002-linux-toolkit.patch"
test -f "$ROOT/patches/dropped/kanso-posix-workarounds.patch"

if grep -q 'set_define("XP_KANSO"' "$ROOT/patches/0001-kanso-widget.patch" \
	"$ROOT/patches/0002-linux-toolkit.patch"; then
	fail "applied series defines XP_KANSO"
fi
if grep -q '"-lroot"' "$ROOT/patches/0001-kanso-widget.patch"; then
	fail "widget still links libroot"
fi
if grep -q 'cubeb_kanso' "$ROOT/patches/0001-kanso-widget.patch"; then
	fail "kanso audio backend is in the applied series"
fi
grep -q 'quinn-udp' "$ROOT/patches/dropped/kanso-posix-workarounds.patch"
grep -q 'target_is_kanso' "$ROOT/patches/dropped/kanso-posix-workarounds.patch"
grep -q 'cairo-kanso' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'OSPreferences_linux' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'toolkit_kanso' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'pkg_check_modules("GLIB"' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'MessagePumpDefault' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'gXdgTelemetry' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q -- '-lkanso' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'GLIB_LIBS' "$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'toolkit in ("gtk", "android", "kanso")' \
	"$ROOT/patches/0002-linux-toolkit.patch"
grep -q 'elif defined(MOZ_WIDGET_GTK) || defined(MOZ_WIDGET_KANSO)' \
	"$ROOT/patches/0002-linux-toolkit.patch"
grep -q -- '-march=x86-64' "$ROOT/mozconfig"
if grep -q 'native' "$ROOT/mozconfig"; then
	fail "mozconfig names the host CPU"
fi
grep -q 'audio-backends=kanso' "$ROOT/mozconfig"
if grep -q 'alsa' "$ROOT/mozconfig"; then
	fail "mozconfig still enables ALSA"
fi
grep -q '0009-cubeb-kanso.patch' "$ROOT/patches/series"
grep -q 'cubeb_kanso.cpp' "$ROOT/patches/0009-cubeb-kanso.patch"
grep -q 'USE_KANSO' "$ROOT/patches/0009-cubeb-kanso.patch"
grep -q 'kanso/system/service/media_rings' "$ROOT/patches/0009-cubeb-kanso.patch"
grep -q '^applications Iceweasel$' "$ROOT/../../data/deskbar/categories"
grep -q '0005-drm-app-debug.patch' "$ROOT/patches/series"
grep -q 'KansoAppDebug' "$ROOT/patches/0005-drm-app-debug.patch"
grep -q '/tmp/iceweasel-app-debug.log' "$ROOT/patches/0005-drm-app-debug.patch"
grep -q 'hdmi=not-consulted' "$ROOT/patches/0005-drm-app-debug.patch"
grep -q '0006-videoplayback-log.patch' "$ROOT/patches/series"
grep -q 'KansoLogVideoPlayback' "$ROOT/patches/0006-videoplayback-log.patch"
grep -q 'videoplayback' "$ROOT/patches/0006-videoplayback-log.patch"
grep -q '0007-haiku-exthandler.patch' "$ROOT/patches/series"
test -f "$ROOT/patches/0007-haiku-exthandler.patch"
grep -q 'nsMIMEInfoHaiku' "$ROOT/patches/0007-haiku-exthandler.patch"
grep -q 'osdir = "haiku"' "$ROOT/patches/0007-haiku-exthandler.patch"
grep -q 'be_roster->Launch' "$ROOT/patches/0007-haiku-exthandler.patch"
grep -q 'storage/MimeType.h' "$ROOT/patches/0007-haiku-exthandler.patch"
grep -q '^-if CONFIG\["MOZ_WIDGET_TOOLKIT"\] in ("gtk", "kanso"):' \
	"$ROOT/patches/0007-haiku-exthandler.patch"
grep -q '^+if CONFIG\["MOZ_WIDGET_TOOLKIT"\] == "gtk":' \
	"$ROOT/patches/0007-haiku-exthandler.patch"
grep -q '^+elif CONFIG\["MOZ_WIDGET_TOOLKIT"\] == "kanso":' \
	"$ROOT/patches/0007-haiku-exthandler.patch"
if grep -q 'MOZ_WIDGET_TOOLKIT"\] == "haiku"' \
	"$ROOT/patches/0007-haiku-exthandler.patch"; then
	fail "exthandler still keys off the haiku toolkit name"
fi
if grep -q 'XP_HAIKU\|XP_KANSO' "$ROOT/patches/0007-haiku-exthandler.patch"; then
	fail "haiku exthandler defines an OS target"
fi
if grep -q '^+.*"unix/nsGNOMERegistry.cpp"' \
	"$ROOT/patches/0007-haiku-exthandler.patch"; then
	fail "exthandler patch adds the GNOME registry"
fi
grep -q 'GetPossibleLocalHandlers' "$ROOT/patches/0007-haiku-exthandler.patch"
grep -q 'GetSupportingApps' "$ROOT/patches/0007-haiku-exthandler.patch"
grep -q 'file.name' "$ROOT/patches/0007-haiku-exthandler.patch"
if grep -q 'SetPreferredApp\|FindApp' "$ROOT/patches/0007-haiku-exthandler.patch"; then
	fail "chooser writes the Kanso database or looks the binary up by signature"
fi
grep -q 'application/x-vnd.Be.URL.http' "$ROOT/Iceweasel.rdef"
grep -q 'application/x-vnd.Be.URL.https' "$ROOT/Iceweasel.rdef"
grep -q 'text/html' "$ROOT/Iceweasel.rdef"
grep -q 'text/xml' "$ROOT/Iceweasel.rdef"
grep -q 'application/xhtml+xml' "$ROOT/Iceweasel.rdef"
grep -q 'apply_defaults' "$ROOT/../../../../scripts/kanso-bootattrs.sh"
if grep -q 'ensure_browser' "$ROOT/../../../../scripts/kanso-bootattrs.sh"; then
	fail "bootattrs still hardcodes the browser"
fi
grep -q 'application/x-vnd.Kanso-Iceweasel' \
	"$ROOT/../../data/default-apps"
grep -q 'text/html application/x-vnd.Kanso-Iceweasel' \
	"$ROOT/../../data/default-apps"
grep -q 'application/x-vnd.be.url.https application/x-vnd.Kanso-Iceweasel' \
	"$ROOT/../../data/default-apps"
grep -q 'application/x-vnd.Kanso-Iceweasel' \
	"$ROOT/../../data/mime_db/text/html"
grep -q 'application/x-vnd.Kanso-Iceweasel' \
	"$ROOT/../../data/mime_db/text/xml"
grep -q 'application/x-vnd.Kanso-Iceweasel' \
	"$ROOT/../../data/mime_db/application/x-vnd.be.url.https"
echo PASS
