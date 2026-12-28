#!/bin/sh
# kanso-perf on|off|status|report [LINES]   (guest: /usr/lib/kanso/kanso-perf)
#
# Switches the system's request counters on and off without a restart and
# sums up what they saw. Root only.
#
#   on      FileTree's counters (/etc/kanso/ftprobe, FtProbe.ailang) and
#           PostgreSQL's slow-statement lines (log_min_duration_statement).
#   off     both off again. The logs stay until the next boot or rotation.
#   status  which are on.
#   report  FileTree: requests by verb (calls, total and worst time), the
#           programs that sent them, the slowest requests. PostgreSQL: the
#           statements that took longest in total. LINES limits FileTree to
#           the last LINES report lines (each covers 5 seconds).
#
# FileTree writes /run/kanso/ftprobe.log; PostgreSQL writes
# <data>/log/postgres-<hour>.log (Init_StartPostgres).
set -eu

SWITCH=${KANSO_FTPROBE:-/etc/kanso/ftprobe}
FTLOG=${KANSO_FTPROBE_LOG:-/run/kanso/ftprobe.log}
PGDATA=${KANSO_PG_DATA:-/var/lib/pgsql}
PGSOCK=${KANSO_PG_HOST:-/run/postgresql}
SLOW_MS=${KANSO_PERF_SLOW_MS:-20}

pg() {
	su postgres -s /bin/sh -c "psql -h '$PGSOCK' -d kanso -qAtc \"$1\""
}

pg_on() {
	pg "ALTER SYSTEM SET log_min_duration_statement = '${SLOW_MS}ms'" >/dev/null
	pg "SELECT pg_reload_conf()" >/dev/null
}

pg_off() {
	pg "ALTER SYSTEM RESET log_min_duration_statement" >/dev/null
	pg "SELECT pg_reload_conf()" >/dev/null
}

cmd_on() {
	mkdir -p "$(dirname "$SWITCH")"
	: >"$SWITCH"
	pg_on
	echo "kanso-perf: on. FileTree counts within 256 requests; PostgreSQL logs statements over ${SLOW_MS} ms."
}

cmd_off() {
	rm -f "$SWITCH"
	pg_off
	echo "kanso-perf: off."
}

cmd_status() {
	if [ -e "$SWITCH" ]; then echo "FileTree counters: on"; else echo "FileTree counters: off"; fi
	echo "PostgreSQL slow statements: $(pg 'SHOW log_min_duration_statement')"
	[ -f "$FTLOG" ] && echo "FileTree log: $FTLOG, $(wc -l <"$FTLOG") lines"
	return 0
}

# Sums the 5-second lines: per verb or kernel op, then per program.
report_filetree() {
	lines=$1
	[ -f "$FTLOG" ] || { echo "No FileTree log yet ($FTLOG)."; return 0; }
	echo "== FileTree requests by verb (k: = kernel view, FUSE opcode)"
	printf "%-14s %9s %11s %9s %9s %7s\n" "verb" "calls" "total_ms" "avg_us" "max_ms" "queries"
	grep '^pid=' "$FTLOG" | tail -n "$lines" | awk '
		BEGIN {
			split("LOOKUP FORGET GETATTR SETATTR READLINK SYMLINK - MKNOD MKDIR UNLINK RMDIR RENAME LINK OPEN READ WRITE STATFS RELEASE - FSYNC SETXATTR GETXATTR LISTXATTR REMOVEXATTR FLUSH INIT OPENDIR READDIR RELEASEDIR FSYNCDIR GETLK SETLK SETLKW ACCESS CREATE INTERRUPT BMAP DESTROY IOCTL POLL NOTIFY_REPLY BATCH_FORGET FALLOCATE READDIRPLUS RENAME2 LSEEK", op, " ")
		}
		{
			line = $0
			cut = index(line, " || ")
			if (cut > 0) line = substr(line, 1, cut - 1)
			n = split(line, part, " \\| ")
			for (i = 2; i <= n; i++) {
				split(part[i], f, " ")
				v = f[1]
				if (v ~ /^k[0-9]+$/) {
					code = substr(v, 2) + 0
					if (code in op && op[code] != "-") v = "k:" op[code]
				}
				for (j = 2; j in f; j++) {
					split(f[j], kv, "=")
					if (kv[1] == "n") calls[v] += kv[2]
					if (kv[1] == "us") us[v] += kv[2]
					if (kv[1] == "q") q[v] += kv[2]
					if (kv[1] == "max" && kv[2] > mx[v]) mx[v] = kv[2]
				}
			}
		}
		END {
			for (v in calls)
				printf "%-14s %9d %11.1f %9.0f %9.1f %7d\n", v, calls[v], us[v] / 1000, us[v] / calls[v], mx[v] / 1000, q[v]
		}' | sort -k3 -rn
	echo
	echo "== Programs that sent them"
	printf "%-18s %9s %11s\n" "program" "calls" "total_ms"
	grep '^pid=' "$FTLOG" | tail -n "$lines" | awk '
		{
			n = split($0, part, " \\|\\| ")
			for (i = 2; i <= n; i++) {
				split(part[i], f, " ")
				name = f[2]
				if (f[1] == "other") name = "(other)"
				for (j = 2; j in f; j++) {
					split(f[j], kv, "=")
					if (kv[1] == "n") calls[name] += kv[2]
					if (kv[1] == "us") us[name] += kv[2]
				}
			}
		}
		END {
			for (p in calls) printf "%-18s %9d %11.1f\n", p, calls[p], us[p] / 1000
		}' | sort -k3 -rn | head -16
	echo
	echo "== Slowest requests"
	grep '^slow ' "$FTLOG" | sort -t= -k2 -rn | head -15
}

# Sums PostgreSQL's duration lines by statement text.
report_postgres() {
	logs=$(ls "$PGDATA"/log/postgres-*.log 2>/dev/null || true)
	[ -n "$logs" ] || { echo "No PostgreSQL log yet ($PGDATA/log)."; return 0; }
	echo "== PostgreSQL statements over ${SLOW_MS} ms, by total time"
	# shellcheck disable=SC2086
	cat $logs | awk '
		/duration: [0-9.]+ ms/ {
			match($0, /duration: [0-9.]+ ms/)
			ms = substr($0, RSTART + 10, RLENGTH - 13) + 0
			text = substr($0, RSTART + RLENGTH)
			sub(/^ +(statement|execute [^:]*|parse [^:]*|bind [^:]*): */, "", text)
			text = substr(text, 1, 110)
			calls[text]++
			total[text] += ms
			if (ms > mx[text]) mx[text] = ms
		}
		END {
			for (t in calls) printf "%9.1f ms %6d calls  max %8.1f  %s\n", total[t], calls[t], mx[t], t
		}' | sort -rn | head -15
}

cmd_report() {
	lines=${1:-1000000}
	report_filetree "$lines"
	echo
	report_postgres
}

case "${1:-}" in
	on) cmd_on ;;
	off) cmd_off ;;
	status) cmd_status ;;
	report) cmd_report "${2:-}" ;;
	*) echo "usage: kanso-perf on|off|status|report [LINES]" >&2; exit 2 ;;
esac
