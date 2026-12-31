#!/bin/sh
# Helpers for the one-time network window. PID 1 calls this.
#   running          exit 0 when a dropbear process exists
#   session          exit 0 when a process that is not dropbear descends from it
#   warn             tell shells on a terminal that somebody is signing in
#   down             set every interface except loopback down
#   reap <pid>       stop that process and every descendant
# A file copy or a single remote command has a socket, not a terminal,
# and it still counts: dropbear has logged in and exec'd it. Dropbear
# itself does not count. The listener, and a connection that has not
# logged in, are still dropbear. warn writes only to a terminal, so it
# does not write into that file copy. A process whose parents are not
# dropbear does not count.
# KANSO_PROC, KANSO_NET_SYS, KANSO_RA_DIR, and KANSO_KILL let a test point
# at stand-in trees. kill is a shell builtin, so a test sets KANSO_KILL
# to a real program. KANSO_NOTE_LOG, when set, receives each terminal path
# warn would write.
set -u

mode=${1:-session}
proc=${KANSO_PROC:-/proc}
sysnet=${KANSO_NET_SYS:-/sys/class/net}
msg='Kanso: someone is signing in. This open network ends, and the normal rules apply.'

do_kill() {
	if [ -n "${KANSO_KILL:-}" ]; then
		"$KANSO_KILL" "$1" "$2" 2>/dev/null || true
		return
	fi
	if [ -x /bin/kill ]; then
		/bin/kill "$1" "$2" 2>/dev/null || true
		return
	fi
	if [ -x /usr/bin/kill ]; then
		/usr/bin/kill "$1" "$2" 2>/dev/null || true
		return
	fi
	kill "$1" "$2" 2>/dev/null || true
}

ppid_of() {
	f="$proc/$1/status"
	if [ ! -r "$f" ]; then
		return 1
	fi
	pp=$(sed -n 's/^PPid:[[:space:]]*//p' "$f" | head -n 1 | tr -cd '0-9')
	if [ -z "$pp" ]; then
		return 1
	fi
	printf '%s\n' "$pp"
}

is_dropbear() {
	f="$proc/$1/cmdline"
	if [ ! -r "$f" ]; then
		return 1
	fi
	cmd=$(tr '\0' ' ' < "$f" 2>/dev/null || true)
	case $cmd in
		*dropbear*) return 0 ;;
	esac
	return 1
}

# 0 when an ancestor's command contains dropbear. The process itself
# does not count: a listener is not a signed-in administrator.
under_dropbear() {
	cur=$1
	hops=0
	while [ "$hops" -lt 40 ]; do
		pp=$(ppid_of "$cur") || return 1
		if is_dropbear "$pp"; then
			return 0
		fi
		if [ "$pp" -le 1 ]; then
			return 1
		fi
		cur=$pp
		hops=$((hops + 1))
	done
	return 1
}

note_log() {
	if [ -n "${KANSO_NOTE_LOG:-}" ]; then
		printf '%s\n' "$1" >> "$KANSO_NOTE_LOG"
	fi
}

down_links() {
	for n in "$sysnet"/*; do
		[ -d "$n" ] || continue
		name=$(basename "$n")
		[ "$name" = "lo" ] && continue
		ip link set "$name" down 2>/dev/null || true
		ra="/proc/sys/net/ipv6/conf/$name/accept_ra"
		if [ -n "${KANSO_RA_DIR:-}" ]; then
			ra="$KANSO_RA_DIR/$name"
		fi
		if [ -n "${KANSO_RA_DIR:-}" ] || [ -w "$ra" ]; then
			printf '0\n' > "$ra" 2>/dev/null || true
		fi
	done
}

# Descendants are listed before any signal. Once the parent exits they
# are reparented to pid 1, and a later walk cannot tell they were its
# children. Deepest first, then the parent. A second pass uses SIGKILL
# for whatever of that list is still there.
collect_descendants() {
	target=$1
	list=$2
	: > "$list"
	for d in "$proc"/[0-9]*; do
		[ -d "$d" ] || continue
		pid=$(basename "$d")
		[ "$pid" = "$target" ] && continue
		depth=0
		cur=$pid
		hit=0
		hops=0
		while [ "$hops" -lt 40 ]; do
			pp=$(ppid_of "$cur") || break
			depth=$((depth + 1))
			if [ "$pp" = "$target" ]; then
				hit=1
				break
			fi
			if [ "$pp" -le 1 ]; then
				break
			fi
			cur=$pp
			hops=$((hops + 1))
		done
		if [ "$hit" -eq 1 ]; then
			printf '%s %s\n' "$depth" "$pid" >> "$list"
		fi
	done
}

signal_list() {
	sig=$1
	list=$2
	if [ ! -s "$list" ]; then
		return 0
	fi
	sort -k1,1nr -k2,2n "$list" | while read -r depth pid; do
		do_kill "$sig" "$pid"
	done
}

reap_tree() {
	target=${1:-}
	case $target in
		''|*[!0-9]*) return 0 ;;
	esac
	if [ "$target" -le 1 ]; then
		return 0
	fi
	list=$(mktemp)
	collect_descendants "$target" "$list"
	signal_list -TERM "$list"
	do_kill -TERM "$target"
	sleep 1
	signal_list -KILL "$list"
	if [ -d "$proc/$target" ]; then
		do_kill -KILL "$target"
	fi
	rm -f "$list"
}

if [ "$mode" = "down" ]; then
	down_links
	exit 0
fi

if [ "$mode" = "reap" ]; then
	reap_tree "${2:-}"
	exit 0
fi

found=1
any=1
for d in "$proc"/[0-9]*; do
	[ -r "$d/cmdline" ] || continue
	pid=$(basename "$d")
	cmd=$(tr '\0' ' ' < "$d/cmdline" 2>/dev/null || true)
	case $cmd in
		*dropbear*) any=0 ;;
	esac
	# session: any authenticated child. The command's own name is not
	# dropbear, which is what keeps out a connection that has not logged in.
	if [ "$mode" = "session" ]; then
		if is_dropbear "$pid"; then
			continue
		fi
		if under_dropbear "$pid"; then
			found=0
		fi
		continue
	fi
	if [ "$mode" != "warn" ]; then
		continue
	fi
	fd0=$(readlink "$d/fd/0" 2>/dev/null || true)
	case $fd0 in
		/dev/pts/*|/dev/tty*)
			if under_dropbear "$pid"; then
				note_log "$fd0"
				# A vanished terminal makes the shell print "cannot
				# create" before the command's own redirection applies.
				if [ -w "$fd0" ]; then
					printf '%s\n' "$msg" > "$fd0" 2>/dev/null || true
				fi
			fi
			;;
	esac
done

if [ "$mode" = "running" ]; then
	exit "$any"
fi
if [ "$mode" = "warn" ]; then
	exit 0
fi
exit "$found"
