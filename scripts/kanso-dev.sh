#!/bin/sh
# Fast edit → run loop against a running QEMU guest. No image rebuild.
#
# Builds Kanso incrementally with buildroot's cross toolchain (same GCC and
# glibc as the guest), stages the guest files, and copies only what changed
# into the running guest over SSH. The image only needs rebuilding
# (scripts/kanso-buildroot.sh) when the base system changes: packages, kernel,
# defconfig, fonts, rootfs overlay.
#
# usage: scripts/kanso-dev.sh [options] [build] [push] [restart]
#        (no command = build push restart)
#   build     cmake + ninja in <src>/build-guest, then stage to build-guest/stage
#   push      copy files changed since the last push into the guest
#   restart   kill the guest programs whose binary or library changed; kanso-svc
#             restarts them (restart_policy 'always'). /sbin/init needs a reboot.
# options:
#   --src DIR     source checkout (default: this one; e.g. ~/kanso-wt/LINK)
#   --port N      guest SSH port (default 2223 on 127.0.0.1, 22 with --host)
#   --host H      a real Kanso machine instead of the QEMU guest, e.g.
#                 --host 10.42.0.240 (root SSH, port 22 unless --port)
#   --all         push everything, not just changes (after an image rebuild)
#   --no-tests    don't build or push the test binaries
#   --no-init     skip the AILang build of /sbin/init and kanso-svc
set -e

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$ROOT
HOST=127.0.0.1
PORT=""
ALL=0
TESTS=1
INIT=1
CMDS=""
while [ $# -gt 0 ]; do
	case "$1" in
		--src) SRC=$(cd "$2" && pwd); shift ;;
		--port) PORT=$2; shift ;;
		--host) HOST=$2; shift ;;
		--all) ALL=1 ;;
		--no-tests) TESTS=0 ;;
		--no-init) INIT=0 ;;
		build|push|restart) CMDS="$CMDS $1" ;;
		*) sed -n '2,22p' "$0" >&2; exit 2 ;;
	esac
	shift
done
[ -n "$CMDS" ] || CMDS="build push restart"
if [ -z "$PORT" ]; then
	if [ "$HOST" = 127.0.0.1 ]; then PORT=2223; else PORT=22; fi
fi

BR_OUT=${KANSO_BR_OUT:-$HOME/kanso-br}
TOOLCHAIN=$BR_OUT/host/share/buildroot/toolchainfile.cmake
AILANG=${KANSO_AILANG:-/home/bob/Ailang-Self-Hosting-/ailang.x}
BUILD=$SRC/build-guest
STAGE=$BUILD/stage
PUSHED=$BUILD/pushed-$HOST-$PORT   # mirror of what this target last received
CHANGED=$BUILD/changed-$HOST-$PORT

SSH="ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
	-o LogLevel=ERROR -o ConnectTimeout=5 -p $PORT root@$HOST"

do_build() {
	[ -f "$TOOLCHAIN" ] || {
		echo "no cross toolchain at $BR_OUT; build the image once first" >&2
		exit 1
	}
	export CMAKE_POLICY_VERSION_MINIMUM=3.5
	tests=OFF
	[ "$TESTS" -eq 1 ] && tests=ON
	# kanso-rc is a host tool. The guest compiler must not build it.
	# host/bin is on PATH for flex and bison. Name the host compiler and
	# the system pkg-config anyway: host/bin/pkg-config is the target
	# sysroot wrapper, and a compiler picked off that PATH is the cross one.
	host_tools=$SRC/build-host-tools
	PATH="$BR_OUT/host/bin:$PATH" \
	cmake -S "$SRC" -B "$host_tools" -G Ninja \
		-DCMAKE_C_COMPILER=/usr/bin/gcc \
		-DCMAKE_CXX_COMPILER=/usr/bin/g++ \
		-DPKG_CONFIG_EXECUTABLE=/usr/bin/pkg-config \
		-DKANSO_BUILD_RC_ONLY=ON \
		-DKANSO_BUILD_TESTS=OFF \
		-DFETCHCONTENT_FULLY_DISCONNECTED=ON \
		-DCMAKE_BUILD_TYPE=Release >/dev/null
	PATH="$BR_OUT/host/bin:$PATH" ninja -C "$host_tools" kanso-rc
	# Same options as config/buildroot/package/kanso/kanso.mk.
	cmake -S "$SRC" -B "$BUILD" -G Ninja \
		-DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN" \
		-DPKG_CONFIG_EXECUTABLE="$BR_OUT/host/bin/pkg-config" \
		-DCMAKE_BUILD_TYPE=RelWithDebInfo \
		-DFETCHCONTENT_FULLY_DISCONNECTED=ON \
		-DKANSO_BUILD_KITS=ON \
		-DKANSO_LINK_PROGRAMS=ON \
		-DKANSO_BUILD_TESTS=$tests \
		-DKANSO_RC="$host_tools/kanso-rc" >/dev/null
	ninja -C "$BUILD"
	if [ "$INIT" -eq 1 ]; then
		# Import.* is cwd-relative: compile inside src/kanso/init.
		# Quiet unless it fails.
		log=$BUILD/ailang.log
		(cd "$SRC/src/kanso/init" &&
			./ailangc.sh "$AILANG" Init.ailang -o "$BUILD/kanso-init" &&
			./ailangc.sh "$AILANG" ServiceDaemonMain.ailang -o "$BUILD/kanso-svc" &&
			./ailangc.sh "$AILANG" BootSplash.ailang -o "$BUILD/kanso-bootsplash" &&
			./ailangc.sh "$AILANG" LoginScreen.ailang -o "$BUILD/kanso-login" &&
			./ailangc.sh "$AILANG" Accounts.ailang -o "$BUILD/kanso-accounts" &&
			./ailangc.sh "$AILANG" KansoSettings.ailang -o "$BUILD/kanso-settings") \
			>"$log" 2>&1 || { cat "$log" >&2; exit 1; }
	fi
	rm -rf "$STAGE"
	if [ "$TESTS" -eq 1 ]; then
		"$ROOT/scripts/kanso-stage.sh" "$BUILD" "$STAGE" --tests
	else
		"$ROOT/scripts/kanso-stage.sh" "$BUILD" "$STAGE"
	fi
	echo "staged: $(find "$STAGE" -type f | wc -l) files in $STAGE"
}

do_push() {
	[ -d "$STAGE" ] || { echo "nothing staged; run build first" >&2; exit 1; }
	[ "$ALL" -eq 1 ] && rm -rf "$PUSHED"
	mkdir -p "$PUSHED"
	# Changed = content differs from what this guest last got.
	rsync -a --checksum --dry-run --out-format='%n' "$STAGE/" "$PUSHED/" |
		grep -v '/$' >"$CHANGED" || true
	n=$(wc -l <"$CHANGED")
	if [ "$n" -eq 0 ]; then
		echo "push: guest is up to date"
		return 0
	fi
	# Unpack on the rootfs, then rename into place: rename works on a running
	# binary (no ETXTBSY) and the old inode stays valid for running processes.
	# Owned by root on the guest. The host build user's uid is the first
	# account's uid there (1000), and that account must not own /usr.
	# Stage directories are created with the host umask, often 0775.
	# go-w strips group and other write on every archived member.
	# The guest mkdir uses 022 so a new directory is 0755 as well.
	# The files land once in the unpack directory before the rename, and
	# a running program keeps its old inode: ask for twice the size.
	need=$(cd "$STAGE" && tr '\n' '\0' <"$CHANGED" | du -ck --files0-from=- | tail -1 | cut -f1)
	need=$((need * 2 + 20480))
	free=$($SSH 'rm -rf /.kanso-push; df -Pk / | tail -1' | awk '{print $4}')
	if [ "${free:-0}" -lt "$need" ]; then
		echo "push: guest / has ${free:-0} KiB free, push needs $need KiB." >&2
		echo "push: nothing copied. Boot the guest with run-qemu.sh, which grows its disk." >&2
		exit 1
	fi
	(cd "$STAGE" && tar --owner=0 --group=0 --numeric-owner --mode=go-w -cf - -T "$CHANGED") | $SSH '
		set -e
		umask 022
		d=/.kanso-push; trap "rm -rf $d" EXIT; rm -rf $d; mkdir -p $d; tar -xf - -C $d
		cd $d
		find . \( -type f -o -type l \) | while IFS= read -r f; do
			t=${f#.}; mkdir -p "${t%/*}"; mv -f "$f" "$t"
		done
		cd /; rm -rf $d
		chown root:root /usr /usr/bin /usr/lib /usr/sbin /usr/share /usr/local 2>/dev/null || true
		chmod 755 /usr /usr/bin /usr/lib /usr/sbin /usr/share /usr/local 2>/dev/null || true
		sync'  # a guest killed right after a push otherwise keeps empty files
	rsync -a "$STAGE/" "$PUSHED/"
	echo "push: $n file(s)"
	sed 's/^/  \//' "$CHANGED"
	# New apps, MIME types, directory attributes, or menu links: rewrite
	# the xattrs (Init does it at boot). The running registrar caches
	# types; restarting the desktop picks them up.
	if grep -q \
		'^usr/bin/\|^usr/share/kanso/mime_db-src/\|^usr/share/kanso/directory_attrs-src/\|^usr/share/kanso/deskbar/\|^usr/share/kanso/default-apps$\|^usr/lib/kanso/kanso-bootattrs$' \
		"$CHANGED"; then
		$SSH 'rm -f /usr/lib/kanso/kanso-mimedb; [ -x /usr/lib/kanso/kanso-bootattrs ] && /usr/lib/kanso/kanso-bootattrs' ||
			echo "push: kanso-bootattrs failed" >&2
	fi
}

do_restart() {
	[ -s "$CHANGED" ] || { echo "restart: nothing changed"; return 0; }
	progs=""
	if grep -q '^usr/lib/.*\.so$' "$CHANGED"; then
		# A library changed: restart every Kanso program.
		progs=$(ls "$STAGE/usr/bin" 2>/dev/null | grep -v '^kanso-' || true)
	else
		progs=$(sed -n 's|^usr/bin/||p' "$CHANGED" | grep -v '^kanso-' || true)
	fi
	grep -q '^usr/sbin/kanso-svc$' "$CHANGED" && progs="$progs kanso-svc"
	grep -q '^sbin/init$' "$CHANGED" &&
		echo "restart: /sbin/init changed; reboot the guest to run it"
	[ -n "$progs" ] || { echo "restart: no running programs changed"; return 0; }
	# BusyBox has pidof/kill but no pkill.
	for p in $progs; do
		$SSH "pids=\$(pidof $p) && kill \$pids && echo 'restart: $p' || echo 'restart: $p (was not running)'"
	done
}

for c in $CMDS; do
	"do_$c"
done
