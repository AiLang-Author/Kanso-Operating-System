#!/bin/sh
# Buildroot post-fakeroot hook. $1 = target dir.
# Every system account and group in 100-999 has the number system-users.txt
# gives it. Files on an installed machine (/data, /var/lib/pgsql) keep
# their owner numbers across updates, so a number that moves leaves those
# files owned by a different account. The build stops here instead.
set -e
TARGET_DIR="$1"
TABLE="$(CDPATH= cd -- "$(dirname "$0")" && pwd)/system-users.txt"

[ -f "$TABLE" ] || { echo "check-system-ids: $TABLE missing" >&2; exit 1; }
[ -f "$TARGET_DIR/etc/passwd" ] || { echo "check-system-ids: no etc/passwd" >&2; exit 1; }
[ -f "$TARGET_DIR/etc/group" ] || { echo "check-system-ids: no etc/group" >&2; exit 1; }

bad=$(awk '
	FNR == 1 { file++ }
	file == 1 {
		if ($0 ~ /^[ \t]*(#|$)/) next
		if ($1 != "-") uid[$1] = $2
		grp[$3] = $4; next
	}
	file == 2 {
		split($0, f, ":")
		if (f[1] in uid) {
			if (f[3] != uid[f[1]])
				printf "user %s has uid %s, the table says %s\n", f[1], f[3], uid[f[1]]
			seen[f[1]] = 1
		} else if (f[3] >= 100 && f[3] <= 999)
			printf "user %s (uid %s) is not in system-users.txt\n", f[1], f[3]
		next
	}
	file == 3 {
		split($0, f, ":")
		if (f[1] in grp) {
			if (f[3] != grp[f[1]])
				printf "group %s has gid %s, the table says %s\n", f[1], f[3], grp[f[1]]
		} else if (f[3] > 100 && f[3] <= 999) # 100 is the skeleton group "users"
			printf "group %s (gid %s) is not in system-users.txt\n", f[1], f[3]
		next
	}
	END {
		for (u in uid)
			if (!(u in seen))
				printf "note: user %s from system-users.txt is not in the image\n", u
	}
' "$TABLE" "$TARGET_DIR/etc/passwd" "$TARGET_DIR/etc/group")

notes=$(printf '%s\n' "$bad" | grep '^note: ' || true)
bad=$(printf '%s\n' "$bad" | grep -v '^note: ' | grep . || true)
[ -z "$notes" ] || printf '%s\n' "$notes" | sed 's/^/check-system-ids: /' >&2
if [ -n "$bad" ]; then
	echo "check-system-ids: system account numbers moved:" >&2
	printf '%s\n' "$bad" >&2
	exit 1
fi
echo "check-system-ids: system account numbers match system-users.txt"
