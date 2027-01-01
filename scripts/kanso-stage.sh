#!/bin/sh
# Copy a Kanso build tree's guest files into a staging root, laid out as in the
# image. Paths are relative to the build dir, and they are the same for
# buildroot's in-source build ($(@D)) and for kanso-dev.sh's build-guest/.
#
# usage: kanso-stage.sh BUILD_DIR DEST_DIR [--tests]
#
# Keep in step with KANSO_INSTALL_TARGET_CMDS in
# config/buildroot/package/kanso/kanso.mk (which should call this script).
set -e

BUILD=$1
DEST=$2
TESTS=0
[ "$3" = "--tests" ] && TESTS=1
[ -d "$BUILD" ] && [ -n "$DEST" ] || {
	echo "usage: $0 BUILD_DIR DEST_DIR [--tests]" >&2
	exit 2
}

put() {  # put SRC DEST_PATH: install only if SRC exists, keep going otherwise
	[ -f "$1" ] || return 0
	install -D -m 0755 "$1" "$DEST$2"
}

put "$BUILD/src/kanso/libs/libkanso/libkanso.so" /usr/lib/libkanso.so

# Shared kits (libbe.so, ...) and the programs Schema.ailang starts from /usr/bin.
for t in "$BUILD"/kanso-lib/*.so; do put "$t" "/usr/lib/${t##*/}"; done
for t in "$BUILD"/kanso-bin/*; do
	name=${t##*/}
	# Host-only replicant probe. Not a product app.
	[ "$name" = "repl_probe" ] && continue
	put "$t" "/usr/bin/$name"
done

# App modules named by each thin executable's DT_NEEDED and RUNPATH.
# repl_probe.so is the host test module and is not installed.
if [ -d "$BUILD/lib/kanso/apps" ]; then
	for t in "$BUILD"/lib/kanso/apps/*.so; do
		[ -f "$t" ] || continue
		name=${t##*/}
		[ "$name" = "repl_probe.so" ] && continue
		put "$t" "/usr/lib/kanso/apps/$name"
	done
fi

# Translators. No .so suffix. The roster appends "Translators" to
# find_directory(B_SYSTEM_ADDONS_DIRECTORY), which is /usr/lib/kanso/add-ons.
if [ -d "$BUILD/kanso-addons/Translators" ]; then
	for t in "$BUILD"/kanso-addons/Translators/*; do
		[ -f "$t" ] || continue
		put "$t" "/usr/lib/kanso/add-ons/Translators/${t##*/}"
	done
fi

# Media plugins. Helpers are not plugins: AddOnManager scans every file
# in the plugin directory for instantiate_plugin.
if [ -d "$BUILD/kanso-addons/media/plugins" ]; then
	for t in "$BUILD"/kanso-addons/media/plugins/*.so; do
		[ -f "$t" ] || continue
		put "$t" "/usr/lib/kanso/add-ons/media/plugins/${t##*/}"
	done
fi
if [ -d "$BUILD/kanso-addons/media/helpers" ]; then
	for t in "$BUILD"/kanso-addons/media/helpers/*.so; do
		[ -f "$t" ] || continue
		put "$t" "/usr/lib/kanso/${t##*/}"
	done
fi
# Input-server add-ons. No suffix. AddOnManager scans
# find_directory(B_SYSTEM_ADDONS_DIRECTORY)/input_server/<kind>
# and classifies each file by that path.
if [ -d "$BUILD/kanso-addons/input_server" ]; then
	find "$BUILD/kanso-addons/input_server" -type f | while read -r t; do
		rel=${t#"$BUILD/kanso-addons/input_server/"}
		put "$t" "/usr/lib/kanso/add-ons/input_server/$rel"
	done
fi

if [ -f "$BUILD/lib/kanso/game_smoke" ]; then
	put "$BUILD/lib/kanso/game_smoke" /usr/lib/kanso/game_smoke
fi

for t in kanso-fbtest kanso-evtest kanso-hwdemo; do
	put "$BUILD/src/kanso/tools/$t" "/usr/bin/$t"
done
put "$BUILD/src/kanso/tools/kanso-coldplug" /usr/lib/kanso/kanso-coldplug
put "$BUILD/src/kanso/tools/kanso-disk" /usr/sbin/kanso-disk
put "$BUILD/src/kanso/tools/kanso-power" /usr/bin/kanso-power
put "$BUILD/src/kanso/tools/kanso-keymap" /usr/bin/kanso-keymap
# Text keymaps become Haiku binary maps under /usr/share/kanso/Keymaps.
# No /etc/kanso/keymap: a missing file is the US login default.
sh "$(dirname "$0")/../src/kanso/tools/keymap/build-keymaps.sh" "$DEST"
# JAIL-001. The probe has its own directory: the launcher checks that
# every directory above a jailed program is root's.
put "$BUILD/src/kanso/tools/kanso-jaild" /usr/lib/kanso/kanso-jaild
put "$BUILD/src/kanso/tools/kanso-jailprobe" /usr/lib/kanso/jailprobe/kanso-jailprobe
put "$BUILD/src/kanso/tools/kanso-vscode-window" /usr/lib/kanso/vscode/kanso-vscode-window
put "$BUILD/src/kanso/tools/kanso-jailrun" /usr/bin/kanso-jailrun
put "$BUILD/src/kanso/tools/kanso-dev" /usr/bin/kanso-dev
put "$BUILD/src/kanso/tools/kanso-tools" /usr/bin/kanso-tools
put "$BUILD/src/kanso/tools/kanso-lan" /usr/bin/kanso-lan
put "$BUILD/src/kanso/tools/kanso-net-once" /usr/bin/kanso-net-once
put "$BUILD/src/kanso/tools/kpac-cli" /usr/bin/kpac-cli
put "$BUILD/src/kanso/tools/kpac/kpac" /usr/bin/kpac
put "$BUILD/src/kanso/tools/kpac-activate/kpac-activate" /usr/bin/kpac-activate
put "$(dirname "$0")/kpac-activate-helper" /usr/lib/kanso/kpac-activate-helper
put "$(dirname "$0")/kanso-power-helper" /usr/lib/kanso/kanso-power-helper
put "$(dirname "$0")/kanso-searxng" /usr/lib/kanso/kanso-searxng
# A Desktop folder for each paired phone.
if [ -f "$BUILD/lib/kanso/phone_server" ]; then
	put "$BUILD/lib/kanso/phone_server" /usr/lib/kanso/phone_server
fi
# Sound on Bluetooth speakers and headsets.
if [ -f "$BUILD/lib/kanso/bluetooth_audio" ]; then
	put "$BUILD/lib/kanso/bluetooth_audio" /usr/lib/kanso/bluetooth_audio
fi
# The printer service and the settings of the CUPS it runs. Only with it: the
# base system without CUPS has no use for the files.
if [ -f "$BUILD/lib/kanso/kanso-printers" ]; then
	put "$BUILD/lib/kanso/kanso-printers" /usr/lib/kanso/kanso-printers
	install -D -m 0644 "$(dirname "$0")/../src/kanso/servers/printers/ipp-usb.conf" \
		"$DEST/etc/ipp-usb/ipp-usb.conf"
	for t in cupsd.conf cups-files.conf; do
		install -D -m 0644 "$(dirname "$0")/../src/kanso/servers/printers/$t" \
			"$DEST/etc/cups/$t"
	done
fi
put "$BUILD/src/kanso/tools/kanso-cli-run" /usr/lib/kanso/kanso-cli-run
put "$BUILD/src/kanso/kits/media/media_tone" /usr/bin/media_tone

# Iceweasel ESR (G33). The engine is built outside cmake, into
# ICEWEASEL_DIST or ~/kanso-wt/BROWSER-kanso/obj/dist. The Deskbar program
# is the launcher /usr/bin/Iceweasel, staged with the other apps.
# A release takes both engines from the signed store packages instead:
# KANSO_IMAGE_ENGINES names the list scripts/kanso-image-kpacs.sh printed,
# one "<name> <version> <unpacked root>" line per package, and
# KANSO_REQUIRE_ENGINES=1 stops the stage when an engine is missing.
IW=${ICEWEASEL_DIST:-$HOME/kanso-wt/BROWSER-kanso/obj/dist}
IW_BIN=$IW/bin
MH=${MAILHOUND_DIST:-$HOME/kanso-wt/MAILHOUND-obj/obj/dist}
MH_BIN=$MH/bin
if [ -n "${KANSO_IMAGE_ENGINES:-}" ]; then
	[ -f "$KANSO_IMAGE_ENGINES" ] || {
		echo "kanso-stage: KANSO_IMAGE_ENGINES: no file $KANSO_IMAGE_ENGINES" >&2
		exit 1
	}
	# The image seeder registers each package at the version listed here,
	# so the store's next version replaces it the normal way.
	VERSIONS="$DEST/usr/share/kanso/image-kpacs.versions"
	mkdir -p "$(dirname "$VERSIONS")"
	: >"$VERSIONS"
	while read -r ename eversion eroot; do
		case "$ename" in
		iceweasel) IW_BIN=$eroot/usr/lib/iceweasel ;;
		mailhound) MH_BIN=$eroot/usr/lib/mailhound ;;
		*)
			# An ordinary store app (MediaWerks): its /usr/bin launcher and
			# /usr/lib/kanso/<name> tree go in as the package lays them out.
			[ -d "$eroot/usr" ] || {
				echo "kanso-stage: $ename has no usr/ tree in $eroot" >&2
				exit 1
			}
			cp -a "$eroot/usr/." "$DEST/usr/"
			;;
		esac
		printf '%s %s\n' "$ename" "$eversion" >>"$VERSIONS"
		echo "kanso-stage: $ename $eversion from the signed store package"
	done <"$KANSO_IMAGE_ENGINES"
fi
if [ -x "$IW_BIN/iceweasel" ]; then
	mkdir -p "$DEST/usr/lib/iceweasel"
	# dist/bin is a development tree. application.ini, dependentlibs.list,
	# and the chrome and JS files are symlinks into the objdir and the
	# Gecko source. Copy the targets. A preserved symlink does not exist
	# on the image, and XPCOM exits before it opens libxul.
	cp -aL "$IW_BIN/." "$DEST/usr/lib/iceweasel/"
fi
# The engine was linked against librenku.so, the port layer before the
# rename to libkanso. libxul takes 16 port, sem and thread calls from it,
# all exported by libkanso.so. Loaded together, the two copies hold two
# port tables, and in a jail the stale copy cannot reach the registrar.
# Point libxul at libkanso.so so the engine loads one port layer.
XUL="$DEST/usr/lib/iceweasel/libxul.so"
if [ -f "$XUL" ] && readelf -d "$XUL" | grep -q 'NEEDED.*\[librenku\.so\]'; then
	PATCHELF=${PATCHELF:-$(command -v patchelf || echo "$HOME/kanso-br/host/bin/patchelf")}
	if [ ! -x "$PATCHELF" ]; then
		echo "kanso-stage: patchelf is needed to relink libxul.so off librenku.so" >&2
		exit 1
	fi
	"$PATCHELF" --replace-needed librenku.so libkanso.so "$XUL"
fi
# policies.json is what Firefox reads at startup, next to the engine.
# Install it on every restage, including one that leaves the engine in
# place. Skipping it kept the previous file, so the next image update
# put the 10 second script watchdog back and playback stopped again.
DATA_IW=$(cd "$(dirname "$0")/../src/kanso/apps/iceweasel" && pwd)
if [ -d "$DEST/usr/lib/iceweasel" ] && [ -f "$DATA_IW/distribution/policies.json" ]; then
	mkdir -p "$DEST/usr/lib/iceweasel/distribution"
	install -m 0644 "$DATA_IW/distribution/policies.json" \
		"$DEST/usr/lib/iceweasel/distribution/policies.json"
fi
# Mail Hound (App Store, Internet-Networking/mailhound): the Thunderbird engine,
# built outside cmake into MAILHOUND_DIST, jailed as Iceweasel is. The
# Deskbar program is the launcher /usr/bin/Mailhound. It uses the same
# system libraries as Iceweasel, staged below.
if [ -x "$MH_BIN/mailhound" ]; then
	mkdir -p "$DEST/usr/lib/mailhound"
	cp -aL "$MH_BIN/." "$DEST/usr/lib/mailhound/"
	rm -f "$DEST/usr/lib/mailhound/libxul.so-gdb.py"
	MXUL="$DEST/usr/lib/mailhound/libxul.so"
	if readelf -d "$MXUL" | grep -q 'NEEDED.*\[librenku\.so\]'; then
		PATCHELF=${PATCHELF:-$(command -v patchelf || echo "$HOME/kanso-br/host/bin/patchelf")}
		if [ ! -x "$PATCHELF" ]; then
			echo "kanso-stage: patchelf is needed to relink Mail Hound's libxul.so off librenku.so" >&2
			exit 1
		fi
		"$PATCHELF" --replace-needed librenku.so libkanso.so "$MXUL"
	fi
fi
# The launchers start these files. Without them a click on Iceweasel or
# Mail Hound shows an alert and nothing else.
if [ "${KANSO_REQUIRE_ENGINES:-0}" = 1 ]; then
	for engine in iceweasel/iceweasel iceweasel/libxul.so \
		mailhound/mailhound mailhound/libxul.so
	do
		[ -f "$DEST/usr/lib/$engine" ] || {
			echo "kanso-stage: /usr/lib/$engine is missing from the image" >&2
			exit 1
		}
	done
fi
# fontconfig and glib come from buildroot in a release image. A
# development engine built against its own copies can still bring them.
DEPS_LIB=${ICEWEASEL_DEPS:-$HOME/kanso-wt/BROWSER-kanso/deps/lib}
if [ -d "$DEPS_LIB" ]; then
	for name in libfontconfig libffi libpcre2-8 \
		libglib-2.0 libgobject-2.0 libgmodule-2.0 libgio-2.0
	do
		for so in "$DEPS_LIB"/${name}.so*; do
			[ -e "$so" ] || continue
			put "$so" "/usr/lib/${so##*/}"
		done
	done
fi

# Deskbar menu. Links are generated from the binaries just staged.
DATA=$(cd "$(dirname "$0")/../src/kanso/data" && pwd)
if [ -f "$DATA/deskbar/menu_entries" ]; then
	install -D -m 0644 "$DATA/deskbar/menu_entries" \
		"$DEST/usr/share/kanso/deskbar/menu_entries"
fi
if [ -f "$DATA/deskbar/categories" ]; then
	"$(dirname "$0")/kanso-deskbar-links.sh" "$DEST" \
		"$DATA/deskbar/categories"
fi
if [ -f "$DATA/default-apps" ]; then
	install -D -m 0644 "$DATA/default-apps" \
		"$DEST/usr/share/kanso/default-apps"
fi

# MIME types and directory attributes. xattrs are applied at boot.
need_bootattrs=0
if [ -d "$BUILD/mime_db-rsrc" ]; then
	mkdir -p "$DEST/usr/share/kanso"
	rm -rf "$DEST/usr/share/kanso/mime_db-src"
	cp -a "$BUILD/mime_db-rsrc" "$DEST/usr/share/kanso/mime_db-src"
	need_bootattrs=1
fi
if [ -d "$BUILD/directory_attrs-rsrc" ]; then
	mkdir -p "$DEST/usr/share/kanso"
	rm -rf "$DEST/usr/share/kanso/directory_attrs-src"
	cp -a "$BUILD/directory_attrs-rsrc" "$DEST/usr/share/kanso/directory_attrs-src"
	need_bootattrs=1
fi
if [ "$need_bootattrs" -eq 1 ]; then
	put "$(dirname "$0")/kanso-bootattrs.sh" /usr/lib/kanso/kanso-bootattrs
fi

# The account's home in FileTree: links to tool state, documents moved in.
put "$(dirname "$0")/kanso-home-setup.sh" /usr/lib/kanso/kanso-home-setup
put "$(dirname "$0")/kanso-mimescan.sh" /usr/lib/kanso/kanso-mimescan

# The request counters' switch and report (FileTree and PostgreSQL).
put "$(dirname "$0")/kanso-perf.sh" /usr/lib/kanso/kanso-perf

# Kanso's first_login scripts, run once per user by the first_login service.
put "$(dirname "$0")/kanso-first-login.sh" /usr/lib/kanso/kanso-first-login
for f in "$(dirname "$0")"/../src/kanso/data/first_login/*.sh; do
	put "$f" "/usr/lib/kanso/first_login/${f##*/}"
done

# kanso-growroot is the Installer under another name (its root helper).
if [ -f "$DEST/usr/bin/Installer" ]; then
	ln -sfn Installer "$DEST/usr/bin/kanso-growroot"
fi
put "$BUILD/kanso-init" /sbin/init
put "$BUILD/src/kanso/init/kanso-ftk-serve" /usr/lib/kanso/kanso-ftk-serve
put "$BUILD/kanso-svc" /usr/sbin/kanso-svc
put "$BUILD/kanso-bootsplash" /usr/lib/kanso/kanso-bootsplash
put "$BUILD/kanso-login" /usr/lib/kanso/kanso-login
put "$BUILD/kanso-accounts" /usr/lib/kanso/kanso-accounts
put "$BUILD/kanso-settings" /usr/lib/kanso/kanso-settings

# Boot and login SVGs plus the VIF font Library.SVG's text path uses.
ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [ -d "$ROOT/src/kanso/data/boot" ]; then
	mkdir -p "$DEST/usr/share/kanso/boot"
	for f in "$ROOT"/src/kanso/data/boot/*; do
		[ -f "$f" ] || continue
		install -m 0644 "$f" "$DEST/usr/share/kanso/boot/${f##*/}"
	done
fi

# Assistant poses, and the model-socket config the desk app reads.
ASSISTANT_DATA=${KANSO_APP_STORE_DIR:-$HOME/Kanso-App-Store}/Productivity-Office/assistant/data
if [ ! -d "$ASSISTANT_DATA" ]; then
	echo "kanso-stage: $ASSISTANT_DATA is missing. Set KANSO_APP_STORE_DIR." >&2
	exit 1
fi
if [ -d "$ASSISTANT_DATA" ]; then
	find "$ASSISTANT_DATA" -type f -print | while read -r f; do
		rel=${f#"$ASSISTANT_DATA/"}
		install -D -m 0644 "$f" "$DEST/usr/share/kanso/assistant/$rel"
	done
fi

# First Night, the video the Assistant offers on a user's first start. Its
# player reads the drawings and the song from the folder it is in.
FIRST_NIGHT=${KANSO_APP_STORE_DIR:-$HOME/Kanso-App-Store}/Multimedia-Audio/first-night
for d in data assets_tvg preview tvgkern.bin; do
	if [ ! -e "$FIRST_NIGHT/$d" ]; then
		echo "kanso-stage: $FIRST_NIGHT/$d is missing. Set KANSO_APP_STORE_DIR." >&2
		exit 1
	fi
	(cd "$FIRST_NIGHT" && find "$d" -type f -print) | while read -r f; do
		install -D -m 0644 "$FIRST_NIGHT/$f" "$DEST/usr/share/kanso/FirstNight/$f"
	done
done
put "$BUILD/ports/first-night/note.x" /usr/share/kanso/FirstNight/note.x

# Login artwork is a tree (wordmark, avatar, icons, cursors). The login
# program rasters these at the live framebuffer size.
if [ -d "$ROOT/src/kanso/data/login" ]; then
	find "$ROOT/src/kanso/data/login" -type f -print | while read -r f; do
		rel=${f#"$ROOT/src/kanso/data/login/"}
		install -D -m 0644 "$f" "$DEST/usr/share/kanso/login/$rel"
	done
fi

# USB bring-up and the hand installer. These are scripts, not build products.
STAGE_BIN=$(cd "$(dirname "$0")" && pwd)
for s in kanso-boot.sh kanso-first-nic.sh kanso-showip.sh kanso-growroot.sh kanso-hwreport.sh kanso-grub-embed.sh kanso-ssh-note.sh; do
	install -D -m 0755 "$STAGE_BIN/$s" "$DEST/usr/lib/kanso/$s"
done
install -D -m 0755 "$STAGE_BIN/kanso-install.sh" "$DEST/usr/sbin/kanso-install"

if [ "$TESTS" -eq 1 ]; then
	for t in \
		src/kanso/libs/libkanso/libkanso_tests \
		src/kanso/libs/hw/kanso_hw_tests \
		src/kanso/libs/tests/errors_test \
		src/kanso/libs/tests/types_test \
		src/kanso/libs/libkanso/l6_transport_helper \
		src/kanso/libs/libkanso/l4_test_addon.so; do
		put "$BUILD/$t" "/usr/lib/kanso/tests/${t##*/}"
	done
fi
