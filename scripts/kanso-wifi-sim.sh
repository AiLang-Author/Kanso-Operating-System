#!/bin/sh
# Fake access point for the QEMU Wi-Fi test. Run as root in the guest.
#
# mac80211_hwsim makes wlan0 and wlan1. wlan1 moves into its own network
# namespace and runs hostapd + dnsmasq. wlan0 stays in the main namespace
# for net_server. The two radios must not share a namespace: the kernel
# would deliver the frames locally and DHCP would not be a real test.
#
# SSID kanso-test, WPA2-PSK password kanso-test-pass.
# The access point is 10.77.0.1/24 and hands out 10.77.0.50-10.77.0.99.
#
# hostapd and dnsmasq are in the dev image only. This script does not
# pass a host Wi-Fi card into the guest.
set -u

SSID=kanso-test
PASS=kanso-test-pass
NS=ap

die() {
	echo "kanso-wifi-sim: $*" >&2
	exit 1
}

[ "$(id -u)" -eq 0 ] || die "run as root"
command -v iw >/dev/null 2>&1 || die "iw is not installed"
command -v hostapd >/dev/null 2>&1 || die "hostapd is not installed (dev image)"
command -v dnsmasq >/dev/null 2>&1 || die "dnsmasq is not installed (dev image)"

modprobe mac80211_hwsim radios=2 || die "mac80211_hwsim did not load"

i=0
while [ "$i" -lt 50 ]; do
	if [ -d /sys/class/net/wlan0 ] && [ -e /sys/class/net/wlan1/phy80211 ]; then
		break
	fi
	# A second run in the same boot already moved wlan1.
	if [ -d /sys/class/net/wlan0 ] && ip netns exec "$NS" ip link show wlan1 >/dev/null 2>&1; then
		break
	fi
	i=$((i + 1))
	sleep 0.1
done
[ -d /sys/class/net/wlan0 ] || die "wlan0 did not appear"

ip netns add "$NS" 2>/dev/null || true
if [ -e /sys/class/net/wlan1/phy80211 ]; then
	phy=$(basename "$(readlink /sys/class/net/wlan1/phy80211)")
	[ -n "$phy" ] || die "wlan1 has no phy"
	iw phy "$phy" set netns name "$NS" || die "could not move $phy into $NS"
fi
ip netns exec "$NS" ip link show wlan1 >/dev/null 2>&1 || die "wlan1 is not in $NS"

if command -v rfkill >/dev/null 2>&1; then
	rfkill unblock wifi || true
fi
ip link set wlan0 up || true

ip netns exec "$NS" ip link set lo up
ip netns exec "$NS" ip link set wlan1 up || die "could not bring wlan1 up"
ip netns exec "$NS" ip addr replace 10.77.0.1/24 dev wlan1 || die "could not address wlan1"

CONF=/run/kanso-wifi-sim-hostapd.conf
cat >"$CONF" <<EOF
interface=wlan1
ssid=${SSID}
hw_mode=g
channel=1
auth_algs=1
wpa=2
wpa_passphrase=${PASS}
wpa_key_mgmt=WPA-PSK
rsn_pairwise=CCMP
EOF

if [ -f /run/kanso-wifi-sim-hostapd.pid ]; then
	kill "$(cat /run/kanso-wifi-sim-hostapd.pid)" 2>/dev/null || true
	rm -f /run/kanso-wifi-sim-hostapd.pid
fi
if [ -f /run/kanso-wifi-sim-dnsmasq.pid ]; then
	kill "$(cat /run/kanso-wifi-sim-dnsmasq.pid)" 2>/dev/null || true
	rm -f /run/kanso-wifi-sim-dnsmasq.pid
fi

ip netns exec "$NS" hostapd -B -P /run/kanso-wifi-sim-hostapd.pid "$CONF" \
	|| die "hostapd failed"
ip netns exec "$NS" dnsmasq \
	--interface=wlan1 \
	--bind-interfaces \
	--except-interface=lo \
	--dhcp-range=10.77.0.50,10.77.0.99,255.255.255.0,12h \
	--dhcp-leasefile=/run/kanso-wifi-sim.leases \
	--no-resolv \
	--pid-file=/run/kanso-wifi-sim-dnsmasq.pid \
	--conf-file=/dev/null \
	|| die "dnsmasq failed"

echo "kanso-wifi-sim: ${SSID} on wlan1 in netns ${NS}; wlan0 stays here"
echo "--- wpa_supplicant ---"
ps -eo pid,args 2>/dev/null | grep '[w]pa_supplicant' || ps | grep '[w]pa_supplicant' || true
echo "--- socket dir ---"
ls -la /var/run/wpa_supplicant 2>/dev/null || echo "(no socket dir yet)"
