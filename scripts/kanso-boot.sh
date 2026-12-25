#!/bin/sh
# Bring-up for a Kanso image. Init runs this when it is installed, and
# keeps the older eth0/dropbear/getty body when it is not (host tests).
# Nothing here waits on a virtio device. Getty on ttyS0 starts only when
# that node exists. No `set -e`: a missing helper is reported and skipped.
set -u

PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

here=$(dirname "$0")

have() { command -v "$1" >/dev/null 2>&1; }

# System log: net_server, dropbear and the helpers write to syslog. Without
# a daemon on /dev/log those messages are lost. 512 KB, two old files.
if have syslogd; then
	mkdir -p /var/log
	syslogd -O /var/log/messages -s 512 -b 2 \
		|| echo "kanso-boot: syslogd failed" >/dev/console
fi

ip_bin=""
if have ip; then
	ip_bin=$(command -v ip)
fi
if [ -n "$ip_bin" ]; then
	"$ip_bin" link set lo up || true
fi

picker=$here/kanso-first-nic.sh
[ -x "$picker" ] || picker=/usr/lib/kanso/kanso-first-nic.sh

kind=""
if [ -f /etc/kanso/image-kind ]; then
	kind=$(cat /etc/kanso/image-kind 2>/dev/null || true)
fi
if [ "$kind" = "usb" ] || [ "$kind" = "installed" ] || [ "$kind" = "live" ]; then
	# The desktop session is not root. This helper accepts one install
	# request and runs kanso-install. It forks and returns.
	if [ -x /usr/bin/Installer ]; then
		/usr/bin/Installer --helper || echo "kanso-boot: installer helper failed" >/dev/console
	fi
	# Drive Setup runs as the signed-in user. This helper opens the disks.
	if [ -x /usr/sbin/kanso-disk ]; then
		/usr/sbin/kanso-disk --helper || echo "kanso-boot: disk helper failed" >/dev/console
	fi
	# The live root is an overlay on a read-only squashfs. There is
	# no partition to grow.
	if [ "$kind" != "live" ]; then
		grow=$here/kanso-growroot.sh
		[ -x "$grow" ] || grow=/usr/lib/kanso/kanso-growroot.sh
		if [ -x "$grow" ]; then
			"$grow" || echo "kanso-boot: grow-root failed" >/dev/console
		fi
	fi
fi

# The package helper is the kpac_activate service. kanso-svc starts it
# and restarts it. This script does not.

# USB ethernet can show up after the root is mounted.
nic=""
i=0
while [ "$i" -lt 15 ]; do
	nic=$("$picker" 2>/dev/null || true)
	[ -n "$nic" ] && break
	i=$((i + 1))
	sleep 1
done
if [ -n "$nic" ] && [ -n "$ip_bin" ]; then
	"$ip_bin" link set "$nic" up || true
fi

if [ ! -x /usr/bin/net_server ]; then
	if [ -n "$nic" ] && have udhcpc; then
		udhcpc -i "$nic" -b || echo "kanso-boot: udhcpc failed" >/dev/console
	fi
else
	echo "kanso-boot: net_server present; skipping udhcpc" >/dev/console
fi

mkdir -p /etc/dropbear /var/run || true
mode=""
if [ -f /etc/kanso/ssh-mode ]; then
	mode=$(cat /etc/kanso/ssh-mode 2>/dev/null || true)
fi
case $mode in
	off)
		echo "no SSH key was installed at build time; SSH is off" >/dev/console
		;;
	key-only)
		if [ -s /root/.ssh/authorized_keys ] && have dropbear; then
			dropbear -R -s || echo "kanso-boot: dropbear failed" >/dev/console
		else
			echo "no SSH key was installed at build time; SSH is off" >/dev/console
		fi
		;;
	*)
		# QEMU dev image: empty root password, dropbear refuses empty
		# passwords, key login works. Do not pass -s.
		if have dropbear; then
			dropbear -R || echo "kanso-boot: dropbear failed" >/dev/console
		fi
		;;
esac

if have getty; then
	# tty1 is the VESA console. kanso-screen paints the boot SVGs and the
	# login screen there. A getty would draw over both.
	if [ -c /dev/ttyS0 ]; then
		getty -L ttyS0 115200 vt100 &
	fi
else
	echo "kanso-boot: missing getty" >/dev/console
fi

hw=$here/kanso-hwreport.sh
[ -x "$hw" ] || hw=/usr/lib/kanso/kanso-hwreport.sh
ipshow=$here/kanso-showip.sh
[ -x "$ipshow" ] || ipshow=/usr/lib/kanso/kanso-showip.sh
[ -x "$hw" ] && "$hw" >/dev/null 2>&1 &
[ -x "$ipshow" ] && "$ipshow" >/dev/null 2>&1 &

# The engine, only when this image actually carries one. Clients still
# talk to the door, not to port 8080.
model=/var/lib/assistant/SmolLM2-135M-Instruct-Q8_0.gguf
if [ -x /usr/bin/llama-server ] && [ -f "$model" ] && ! pidof llama-server >/dev/null 2>&1; then
	/usr/bin/llama-server -m "$model" --host 127.0.0.1 --port 8080 \
		-a smollm2:135m -c 2048 -t 4 -b 256 -ub 128 --no-warmup \
		>/var/log/llama-server.log 2>&1 &
fi

# The door. Clients use 127.0.0.1:8765. It runs as the account on the
# glass (admin or user1), never root. A root door has no HOME and
# cannot open that account's host socket. The name is written to
# /run/kanso/session-user after login, which is later than this script.
if [ -x /usr/bin/assistant-api ]; then
	(
		i=0
		name=""
		while [ "$i" -lt 180 ]; do
			if [ -s /run/kanso/session-user ]; then
				name=$(tr -cd 'A-Za-z0-9_-' < /run/kanso/session-user)
				break
			fi
			i=$((i + 1))
			sleep 1
		done
		case "$name" in
		[A-Za-z]*) ;;
		*) exit 0 ;;
		esac
		uid=$(id -u "$name" 2>/dev/null) || exit 0
		if [ "$uid" -lt 1000 ]; then
			exit 0
		fi
		home=$(awk -F: -v u="$name" '$1==u { print $6; exit }' /etc/passwd)
		case "$home" in
		/*) ;;
		*) home="/users/$name" ;;
		esac
		if pidof assistant-api >/dev/null 2>&1; then
			exit 0
		fi
		mkdir -p "/run/user/$uid"
		chown "$name:$name" "/run/user/$uid" 2>/dev/null || true
		setsid su -s /bin/sh "$name" -c "exec env HOME=$home USER=$name LOGNAME=$name XDG_RUNTIME_DIR=/run/user/$uid KANSO_SESSION_USER=$name PATH=/usr/bin:/bin /usr/bin/assistant-api" \
			</dev/null >>/var/log/assistant-api.log 2>&1 &
	) </dev/null >/dev/null 2>&1 &
fi

wait
