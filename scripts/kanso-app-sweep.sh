#!/bin/sh
# Sweep every program in the Start menu the way a user starts it: the menu
# item sends B_REFS_RECEIVED with the program's ref to Tracker, and Tracker
# launches it (Deskbar's TDeskbarMenu::DefaultTarget). This script sends the
# same message with hey, as the signed-in user, inside the session, then
# watches what appears, asks it to quit and cleans up.
#
# usage: scripts/kanso-app-sweep.sh [--port N] [--monitor SOCK] [--wait S]
#                                   [--user NAME] [--out DIR] [NAME...]
#   NAME      Start menu names to test (default: every entry of the
#             applications table, which is what the menu shows)
#   --port    guest SSH port (default 2223)
#   --monitor QEMU monitor socket for screenshots
#   --wait    seconds to let each program start (default 10)
#   --user    the signed-in user (default admin)
#   --out     result dir (default build-guest/sweep): results.txt, one
#             screenshot and one process list per program
#
# Result per program:
#   OK       a new process opened a window and quit within 10 s when asked
#   NOQUIT   opened a window, still running 10 s after hey PID quit (often a
#            startup alert: check the screenshot)
#   NOWIN    a new process runs but has no window
#   EXIT     a process started and ended by itself without a window
#   CRASH    a new process died on a signal (kernel segfault line shown)
#   NOSTART  nothing started; Tracker's own alert, if any, is noted
# Exit status: number of programs that are not OK.
#
# Needs a guest with the desktop up and the user signed in. Never run this
# against the host desktop.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
PORT=2223
MON=""
WAIT=10
RUNAS=admin
OUT=$ROOT/build-guest/sweep
NAMES=""
while [ $# -gt 0 ]; do
	case "$1" in
		--port) PORT=$2; shift ;;
		--monitor) MON=$2; shift ;;
		--wait) WAIT=$2; shift ;;
		--user) RUNAS=$2; shift ;;
		--out) OUT=$2; shift ;;
		-h|--help) sed -n '2,29p' "$0"; exit 0 ;;
		*) NAMES="$NAMES
$1" ;;
	esac
	shift
done
mkdir -p "$OUT"
RESULTS=$OUT/results.txt

SSH="ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
	-o LogLevel=ERROR -o ConnectTimeout=5 -o BatchMode=yes -p $PORT root@127.0.0.1"

$SSH 'pidof app_server >/dev/null && pidof FileManager >/dev/null' || {
	echo "no desktop (app_server, FileManager) in the guest on port $PORT" >&2
	exit 255
}

# Guest helper: as-user CMD... runs CMD as the user inside the session.
$SSH 'cat > /tmp/sweep-as-user.sh' <<'R'
user=$1; shift
uid=$(id -u "$user") || exit 1
echo $$ > /sys/fs/cgroup/kanso/session-$uid/apps/cgroup.procs || exit 1
export XDG_RUNTIME_DIR=/run/user/$uid KANSO_SESSION_USER=$user
exec su -s /bin/sh "$user" -c 'cd; exec "$@"' sh "$@"
R

# Guest helper: one program. sweep-one USER WAIT PATH prints
# RESULT<TAB>DETAIL<TAB>PIDS.
$SSH 'cat > /tmp/sweep-one.sh' <<'R'
user=$1 wait=$2 path=$3
noise='^(sh|su|ssh|sshd|sleep|ps|cat|grep|awk|sort|comm|dmesg|hey|timeout|tr|wc|head|tail|setsid|kill|sed)$'
pids() {
	ps -o pid=,user=,comm= | awk -v n="$noise" -v u="$user" '$2 == u && $3 !~ n { print $1 }' | sort
}
windows() {  # windows PID: the window thread names, space separated
	cat /proc/$1/task/*/comm 2>/dev/null | grep '^w>' | tr '\n' ' '
}
tracker_windows() {
	cat /proc/$(pidof FileManager)/task/*/comm 2>/dev/null | grep -c '^w>'
}
mark=$(dmesg | wc -l)
pids > /tmp/sweep-before
tw=$(tracker_windows)
timeout 10 sh /tmp/sweep-as-user.sh "$user" hey FileManager load "file($path)" >/dev/null 2>&1
sleep "$wait"
pids > /tmp/sweep-after
new=$(comm -13 /tmp/sweep-before /tmp/sweep-after | tr '\n' ' ')
started=$(echo $new | wc -w)
seg=$(dmesg | tail -n +$((mark + 1)) | grep -m1 segfault)
win=""
winpid=""
for p in $new; do
	w=$(windows $p)
	if [ -n "$w" ]; then
		win="$win$w"
		winpid="$winpid $p"
	fi
done
if [ -n "$winpid" ]; then
	for p in $winpid; do
		timeout 10 sh /tmp/sweep-as-user.sh "$user" hey $p quit >/dev/null 2>&1
	done
	i=0
	left=1
	while [ $i -lt 10 ]; do
		left=0
		for p in $winpid; do kill -0 $p 2>/dev/null && left=1; done
		[ $left -eq 0 ] && break
		sleep 1
		i=$((i + 1))
	done
	if [ $left -eq 0 ]; then
		printf 'OK\t%s\t%s\n' "$win" "$new"
	else
		printf 'NOQUIT\t%s\t%s\n' "$win" "$new"
	fi
elif [ -n "$seg" ]; then
	printf 'CRASH\t%s\t%s\n' "$seg" "$new"
elif [ "$started" -gt 0 ] && [ -n "$(for p in $new; do kill -0 $p 2>/dev/null && echo $p; done)" ]; then
	printf 'NOWIN\t%s\t%s\n' "running, no window" "$new"
elif [ "$(tracker_windows)" -gt "$tw" ]; then
	printf 'NOSTART\t%s\t%s\n' "FileManager showed an alert" ""
elif [ "$started" -gt 0 ]; then
	printf 'EXIT\t%s\t%s\n' "started and ended without a window" "$new"
else
	printf 'NOSTART\t%s\t%s\n' "no process started" ""
fi
R

# The Start menu: section, name and program of every entry.
MENU=$OUT/menu.tsv
$SSH "psql -h /run/postgresql -U postgres -d kanso -At -F '	' -c \
	'SELECT section, name, path FROM applications ORDER BY section, name'" \
	< /dev/null > "$MENU"
[ -s "$MENU" ] || { echo "the applications table is empty or unreadable" >&2; exit 255; }

shot() {  # shot FILE.png
	[ -n "$MON" ] && [ -S "$MON" ] || return 0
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
    pass
P
}

fail=0
printf '%-14s %-24s %-7s %s\n' SECTION NAME RESULT DETAIL | tee "$RESULTS"
while IFS='	' read -r section name path; do
	[ -n "$path" ] || continue
	if [ -n "$NAMES" ] && ! printf '%s\n' "$NAMES" | grep -qxF "$name"; then
		continue
	fi
	file=$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '_')
	# Deskbar and FileManager are the running desktop. Asking FileManager
	# to open itself shows an alert that holds every launch queued behind it.
	case "$path" in
	/usr/bin/FileManager|/usr/bin/Deskbar)
		printf '%-14s %-24s %-7s %s\n' "$section" "$name" SKIP \
			"the running desktop" | tee -a "$RESULTS"
		continue ;;
	esac
	line=$($SSH "sh /tmp/sweep-one.sh '$RUNAS' '$WAIT' '$path'" </dev/null)
	result=$(printf '%s' "$line" | cut -f1)
	detail=$(printf '%s' "$line" | cut -f2 | cut -c1-90)
	new=$(printf '%s' "$line" | cut -f3)
	shot "$OUT/$file.png"
	# Whatever is left of it goes, so the next program starts clean.
	if [ -n "$new" ]; then
		$SSH "for p in $new; do ps -o pid=,args= | awk -v p=\$p '\$1 == p'; done; kill -9 $new 2>/dev/null" \
			</dev/null > "$OUT/$file.procs" 2>&1
	fi
	[ -n "$result" ] || { result=ERROR; detail="no answer from the guest"; }
	[ "$result" = OK ] || fail=$((fail + 1))
	printf '%-14s %-24s %-7s %s\n' "$section" "$name" "$result" "$detail" \
		| tee -a "$RESULTS"
done < "$MENU"
echo "results, screenshots and process lists: $OUT"
exit $fail
