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

# KPac activation. Root listens on the abstract socket \0kanso/kpac.
# Not an Init unit. The helper does not return and does not daemonize,
# so detach it from this script's wait.
if [ -x /usr/bin/kpac-activate ]; then
	mkdir -p /var/log/kanso || true
	(
		setsid /usr/bin/kpac-activate --helper \
			>>/var/log/kanso/kpac-helper.log 2>&1 </dev/null &
	) || echo "kanso-boot: kpac helper failed" >/dev/console
fi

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

wait
