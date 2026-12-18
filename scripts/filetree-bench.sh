#!/bin/sh
# FileTree speed and leak check. Runs inside a Kanso guest or PC, as root,
# with an account signed in:
#   ssh -p 2223 root@127.0.0.1 'sh -s' < scripts/filetree-bench.sh
#   ssh -p 2223 root@127.0.0.1 'sh -s admin 200' < scripts/filetree-bench.sh
# usage: filetree-bench.sh [account] [files]
#
# Seconds per step, the CPU each side used, and the queries and system
# calls behind one stat and one small create. With /etc/kanso/ftprobe
# present at boot it also prints the bytes the server kept: live= after
# the run, once a new probe line has been written, minus live= before
# the first step. That is 0. A listing freed in the next 5 s line does
# not show as kept.
WHO=${1:-admin}
N=${2:-200}
HOMEDIR=/users/$WHO
LOG=/run/kanso/ftprobe.log
D=$HOMEDIR/.ftbench.$$
JOB=/tmp/ftbench.$$.sh
OUT=/tmp/ftbench.$$.out
trap 'rm -f "$JOB" "$OUT"; su "$WHO" -c "rm -rf $D"' EXIT

# The server is the init child that holds /dev/fuse.
F=
for p in /proc/[0-9]*; do
	[ "$(readlink "$p/exe")" = /sbin/init ] || continue
	ls -l "$p/fd" 2>/dev/null | grep -q /dev/fuse && F=${p#/proc/}
done
[ "${F:-1}" != 1 ] || { echo "no file-tree server; sign in first" >&2; exit 1; }
su "$WHO" -c "mkdir $D" || exit 1

# The server's live= on its newest probe line.
live_of() {
	awk -v p="$1" '
		index($0, "pid=" p " ") == 1 {
			n = split($0, a, " ")
			for (i = 1; i <= n; i++)
				if (substr(a[i], 1, 5) == "live=")
					v = substr(a[i], 6)
		}
		END { print v + 0 }
	' "$LOG"
}

# Block until the probe log grows, or about 12 s pass.
wait_line() {
	n=$(wc -l < "$LOG")
	i=0
	while [ "$(wc -l < "$LOG")" = "$n" ] && [ "$i" -lt 40 ]; do
		sleep 0.3
		i=$((i + 1))
	done
}

cpu() { awk '{print $14+$15}' "/proc/$1/stat"; }
pgcpu() {
	t=0
	for p in $(ps -o pid,args | awk '/postgres: .*_user kanso/ && !/awk/ {print $1}'); do
		t=$((t + $(cpu "$p")))
	done
	echo $t
}

cat > "$JOB" <<'X'
cd "$1" && n=$2 || exit 1
t() {
	s=$(cut -d' ' -f1 /proc/uptime); "$@" >/dev/null 2>&1
	e=$(cut -d' ' -f1 /proc/uptime)
	echo "$s $e" | awk -v k="$1" '{printf "%-8s %6.2f s\n", k, $2 - $1}'
}
create() { mkdir d; i=0; while [ $i -lt $n ]; do echo hi > d/f$i; i=$((i+1)); done; }
list() { ls -l d; }
read_all() { cat d/f*; }
write_20m() { dd if=/dev/zero of=big bs=128k count=160; }
read_20m() { dd if=big of=/dev/null bs=128k; }
remove() { rm -r d big; }
for op in create list read_all write_20m read_20m remove; do t $op; done
X
chmod 755 "$JOB"
LIVE0=0
if [ -s "$LOG" ]; then
	wait_line
	LIVE0=$(live_of "$F")
fi
f0=$(cpu "$F"); p0=$(pgcpu)
echo "== $N files, server pid $F"
su "$WHO" -c "sh $JOB $D $N"
echo "cpu ticks (100/s): server $(($(cpu "$F") - f0)), postgres $(($(pgcpu) - p0))"

if command -v strace >/dev/null; then
	trace() {
		strace -s 400 -o "$OUT" -p "$F" 2>/dev/null & s=$!
		while grep -q 'TracerPid:[[:space:]]*0' "/proc/$F/status"; do sleep 0.05; done
		su "$WHO" -c "$2" >/dev/null 2>&1
		kill -INT $s; wait $s
		q=$(grep -cE '"[QP]\\0.*(SELECT|INSERT|UPDATE|DELETE)|"B\\0' "$OUT")
		echo "$1: $((q / 20)) queries, $(($(wc -l < "$OUT") / 20)) system calls"
	}
	su "$WHO" -c "mkdir $D/t; for i in $(seq -s ' ' 20); do echo x > $D/t/s\$i; done"
	sleep 2 # past the 1 s entry and attribute timeouts
	# 20 at once, so the shell's own lookups are a small share
	trace "one stat" "stat $D/t/s*"
	trace "one small create" "for i in $(seq -s ' ' 20); do echo hi > $D/t/c\$i; done"
fi

if [ -s "$LOG" ]; then
	wait_line
	LIVE1=$(live_of "$F")
	echo "bytes kept: $((LIVE1 - LIVE0))"
fi
