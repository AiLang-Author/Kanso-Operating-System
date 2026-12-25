#!/bin/sh
# Smoke-test GUI apps in a running Kanso QEMU guest: launch each one, check
# that it stays up and opens a window, catch crashes, take a screenshot.
#
# usage: scripts/kanso-app-smoke.sh [--port N] [--monitor SOCK] [--wait S]
#                                   [--out DIR] [--user NAME] [APP...]
#   APP       program names in the guest's /usr/bin (default: every program
#             there whose name starts with an upper-case letter, i.e. the apps)
#   --port    guest SSH port (default 2223)
#   --monitor QEMU monitor socket for screenshots
#             (default /tmp/kanso-qemu-monitor.sock, run-qemu.sh --headless)
#   --wait    seconds to let each app start (default 6)
#   --user    start the apps as this signed-in user, inside the session, as
#             Deskbar does (default: as root). Sound only works this way.
#   --out     result dir (default build-guest/smoke)
#
# Result per app:  OK      running with at least one window
#                  NOWIN   running, but no window thread (w>...)
#                  EXIT    exited by itself (log tail shown)
#                  CRASH   killed by a signal; the kernel's segfault line shown
#                  NOQUIT  opened a window, but was still running 10 s after
#                          it was asked to quit (hey PID quit)
# Exit status: number of apps that are not OK.
#
# Needs a guest with the desktop up (app_server, registrar, input_server).
# Never run this against the host desktop.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
PORT=2223
MON=/tmp/kanso-qemu-monitor.sock
WAIT=6
OUT=$ROOT/build-guest/smoke
APPS=""
RUNAS=""
while [ $# -gt 0 ]; do
	case "$1" in
		--port) PORT=$2; shift ;;
		--monitor) MON=$2; shift ;;
		--wait) WAIT=$2; shift ;;
		--out) OUT=$2; shift ;;
		--user) RUNAS=$2; shift ;;
		-h|--help) sed -n '2,25p' "$0"; exit 0 ;;
		*) APPS="$APPS $1" ;;
	esac
	shift
done
mkdir -p "$OUT"

SSH="ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
	-o LogLevel=ERROR -o ConnectTimeout=5 -p $PORT root@127.0.0.1"

$SSH 'pidof app_server >/dev/null' || {
	echo "no app_server in the guest on port $PORT" >&2
	exit 255
}
if [ -n "$RUNAS" ]; then
	# run-as USER PROGRAM: join the user's session, note the pid, become PROGRAM.
	$SSH 'cat > /tmp/smoke-run-as.sh' <<'R'
uid=$(id -u "$1") || exit 1
echo $$ > /sys/fs/cgroup/kanso/session-$uid/apps/cgroup.procs || exit 1
rm -f /tmp/smoke-run-as.pid
: > /tmp/smoke-run-as.pid
chown "$1" /tmp/smoke-run-as.pid
export XDG_RUNTIME_DIR=/run/user/$uid KANSO_SESSION_USER=$1
exec su -s /bin/sh "$1" -c 'cd; echo $$ > /tmp/smoke-run-as.pid; exec "$0"' "$2"
R
fi
[ -n "$APPS" ] || APPS=$($SSH 'ls /usr/bin' | grep '^[A-Z]' | grep -v '^Deskbar$')

shot() {  # shot FILE.png
	[ -S "$MON" ] || return 0
	python3 - "$MON" "$1" <<'P' 2>/dev/null
import socket, sys, time, os
mon, png = sys.argv[1], sys.argv[2]
ppm = png[:-4] + ".ppm"
s = socket.socket(socket.AF_UNIX); s.connect(mon); time.sleep(0.3); s.recv(4096)
s.sendall(("screendump %s\n" % ppm).encode()); time.sleep(1)
try:
    from PIL import Image
    Image.open(ppm).save(png); os.remove(ppm)
except Exception:
    pass  # keep the .ppm if PIL is missing
P
}

fail=0
printf '%-22s %-6s %s\n' APP RESULT DETAIL
for app in $APPS; do
	# Launch detached; record the pid, the kernel log position, and the output.
	res=$($SSH "
		mark=\$(dmesg | wc -l)
		if [ "$app" = Depot ]; then
			# Depot refuses root, and the store is started in the session
			# cgroup. The window thread belongs to /usr/bin/Depot, not jailrun.
			rm -f /tmp/smoke-Depot.log
			setsid sh -c 'echo \$\$ > /sys/fs/cgroup/kanso/session-1000/apps/cgroup.procs; exec su -s /bin/sh admin -c \"kanso-jailrun /usr/bin/Depot\"' </dev/null >/tmp/smoke-Depot.log 2>&1 &
			sleep 1
			pid=\$(ps -o pid=,args= | awk '\$2 == \"/usr/bin/Depot\" { print \$1; exit }')
		elif [ -n \"$RUNAS\" ]; then
			setsid sh /tmp/smoke-run-as.sh $RUNAS /usr/bin/$app </dev/null >/tmp/smoke-$app.log 2>&1 &
			sleep 1
			pid=\$(cat /tmp/smoke-run-as.pid)
		else
			( exec /usr/bin/$app >/tmp/smoke-$app.log 2>&1 ) &
			pid=\$!
		fi
		sleep $WAIT
		if kill -0 \$pid 2>/dev/null; then
			if cat /proc/\$pid/task/*/comm 2>/dev/null | grep -q '^w>'; then
				echo OK; cat /proc/\$pid/task/*/comm | grep '^w>' | tr '\n' ' '
			else
				echo NOWIN; tail -n 2 /tmp/smoke-$app.log | tr '\n' ' '
			fi
		else
			seg=\$(dmesg | tail -n +\$((mark + 1)) | grep -m1 \"$app\" )
			if [ -n \"\$seg\" ]; then
				echo CRASH; echo \"\$seg\"
			else
				echo EXIT; tail -n 2 /tmp/smoke-$app.log | tr '\n' ' '
			fi
		fi
		echo \$pid > /tmp/smoke-$app.pid
	")
	status=$(echo "$res" | head -n 1)
	detail=$(echo "$res" | sed -n 2p | cut -c1-110)
	shot "$OUT/$app.png"
	# An app that started is asked to quit, as Deskbar's Quit does, and
	# must be gone within 10 s. One that stays is NOQUIT.
	if [ "$status" = OK ]; then
		asker=""
		[ -n "$RUNAS" ] && asker="su -s /bin/sh $RUNAS -c"
		quit=$($SSH "
			pid=\$(cat /tmp/smoke-$app.pid)
			if [ -n \"$asker\" ]; then
				timeout 10 $asker \"hey \$pid quit\" >/dev/null 2>&1
			else
				timeout 10 hey \$pid quit >/dev/null 2>&1
			fi
			i=0
			while [ \$i -lt 10 ] && kill -0 \$pid 2>/dev/null; do
				sleep 1
				i=\$((i + 1))
			done
			kill -0 \$pid 2>/dev/null && echo NOQUIT || echo QUIT
		")
		[ "$quit" = NOQUIT ] && status=NOQUIT
	fi
	$SSH "kill -9 \$(cat /tmp/smoke-$app.pid) 2>/dev/null; cat /tmp/smoke-$app.log" \
		>"$OUT/$app.log" 2>&1
	printf '%-22s %-6s %s\n' "$app" "$status" "$detail"
	[ "$status" = OK ] || fail=$((fail + 1))
done
echo "screenshots and logs: $OUT"
exit $fail
