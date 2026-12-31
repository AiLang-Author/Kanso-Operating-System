#!/bin/sh
# Stand-in trees for kanso-ssh-note.sh. No root, no real /proc, no real links.
# The connected case is the shape of the image's dropbear: the listener's
# stdin is a socket, the per-connection dropbear's stdin is a socket, and
# the shell owns the terminal. A file copy has a socket too, and it counts.
# A dropbear process whose own stdin is a terminal is the old false pass,
# and it must not count. A connection that has not logged in is still
# dropbear, and it must not count.
set -u
cd "$(dirname "$0")"
note=../../../../scripts/kanso-ssh-note.sh
[ -x "$note" ] || note=$(CDPATH= cd -- "$(dirname "$0")/../../../../scripts" && pwd)/kanso-ssh-note.sh

fail=0
say() { printf '%s\n' "$1"; fail=1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

proc=$tmp/proc
net=$tmp/net
ra=$tmp/ra
mkdir -p "$proc" "$net/lo" "$net/eth0" "$ra"
printf '1\n' > "$ra/eth0"

status_of() {
	printf 'Name:\tstand-in\nPPid:\t%s\n' "$2" > "$proc/$1/status"
}

# Nobody.
if KANSO_PROC=$proc "$note" running; then
	say "running should miss an empty proc"
fi
if KANSO_PROC=$proc "$note" session; then
	say "session should miss an empty proc"
fi

# Listener: dropbear, parent pid 1, stdin is a socket.
mkdir -p "$proc/4/fd"
printf 'dropbear\0-F\0-R\0-s' > "$proc/4/cmdline"
status_of 4 1
ln -s socket "$proc/4/fd/0"
if ! KANSO_PROC=$proc "$note" running; then
	say "running should see the listener"
fi
if KANSO_PROC=$proc "$note" session; then
	say "a listener is not an administrator connecting"
fi

# A local shell on a terminal. Its parent is pid 1, not dropbear.
mkdir -p "$proc/2/fd"
printf '/bin/bash\0' > "$proc/2/cmdline"
status_of 2 1
ln -s /dev/pts/1 "$proc/2/fd/0"
if KANSO_PROC=$proc "$note" session; then
	say "a shell outside dropbear is not an administrator connecting"
fi

# The old fixture: dropbear itself sitting on a terminal, parent pid 1.
# Real dropbear does not look like this, and it must not count.
mkdir -p "$proc/8/fd"
printf '/usr/sbin/dropbear\0-R' > "$proc/8/cmdline"
status_of 8 1
ln -s /dev/pts/8 "$proc/8/fd/0"
if KANSO_PROC=$proc "$note" session; then
	say "a dropbear process on a terminal is not an administrator connecting"
fi

# Per-connection dropbear. Its stdin is the accepted socket, parent is
# the listener. Still nobody on a terminal under dropbear.
mkdir -p "$proc/7/fd"
printf 'dropbear\0' > "$proc/7/cmdline"
status_of 7 4
ln -s socket "$proc/7/fd/0"
if KANSO_PROC=$proc "$note" session; then
	say "a dropbear session with a socket is not an administrator connecting"
fi

# A file copy or one remote command. dropbear execs it after login.
# Its stdin is the socket, not a terminal, and it still counts.
mkdir -p "$proc/11/fd"
printf 'scp\0-t\0/tmp' > "$proc/11/cmdline"
status_of 11 7
ln -s socket "$proc/11/fd/0"
if ! KANSO_PROC=$proc "$note" session; then
	say "a command under dropbear is the administrator connecting"
fi

warnlog=$tmp/warn-socket.log
: > "$warnlog"
KANSO_PROC=$proc KANSO_NOTE_LOG=$warnlog "$note" warn
if [ -s "$warnlog" ]; then
	say "warn should not write to a command that has no terminal"
fi

# The shell dropbear exec'd. It owns the terminal. Its parent is the
# per-connection dropbear.
mkdir -p "$proc/9/fd"
printf '/bin/sh\0' > "$proc/9/cmdline"
status_of 9 7
ln -s /dev/pts/3 "$proc/9/fd/0"
if ! KANSO_PROC=$proc "$note" session; then
	say "the shell under dropbear is the administrator connecting"
fi

warnlog=$tmp/warn.log
: > "$warnlog"
KANSO_PROC=$proc KANSO_NOTE_LOG=$warnlog "$note" warn
if [ "$(cat "$warnlog")" != "/dev/pts/3" ]; then
	say "warn should tell the shell under dropbear, and only that shell"
fi

# reap refuses pid 1 and anything that is not a pid.
killsh=$tmp/kill.sh
cat > "$killsh" <<'EOF'
#!/bin/sh
printf '%s %s\n' "$1" "$2" >> "${KILL_LOG:?}"
EOF
chmod 0755 "$killsh"
killlog=$tmp/kill.log
: > "$killlog"
KILL_LOG=$killlog KANSO_KILL=$killsh KANSO_PROC=$proc "$note" reap 1
KILL_LOG=$killlog KANSO_KILL=$killsh KANSO_PROC=$proc "$note" reap 0
KILL_LOG=$killlog KANSO_KILL=$killsh KANSO_PROC=$proc "$note" reap
if [ -s "$killlog" ]; then
	say "reap should refuse pid 1 and a missing pid"
fi

# Stop the listener. The shell, the remote command, and the session
# dropbear go with it. The local shell and the unrelated dropbear stay.
: > "$killlog"
KILL_LOG=$killlog KANSO_KILL=$killsh KANSO_PROC=$proc "$note" reap 4
expect=$tmp/expect.kill
cat > "$expect" <<'EOF'
-TERM 9
-TERM 11
-TERM 7
-TERM 4
-KILL 9
-KILL 11
-KILL 7
-KILL 4
EOF
if ! cmp -s "$expect" "$killlog"; then
	say "reap should stop the listener and its descendants, deepest first"
	printf 'got:\n' >&2
	cat "$killlog" >&2
fi

# down sets every non-loopback name and clears accept_ra.
ip=$tmp/ip
cat > "$ip" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "$IP_LOG"
EOF
chmod 0755 "$ip"
export IP_LOG=$tmp/ip.log
PATH="$tmp:$PATH" KANSO_NET_SYS=$net KANSO_RA_DIR=$ra "$note" down
if ! grep -q 'link set eth0 down' "$IP_LOG"; then
	say "down should set eth0 down"
fi
if grep -q 'link set lo down' "$IP_LOG"; then
	say "down should leave loopback up"
fi
if [ "$(cat "$ra/eth0")" != "0" ]; then
	say "down should clear accept_ra"
fi

if [ "$fail" -eq 0 ]; then
	printf 'net_once_note: ok\n'
fi
exit "$fail"
