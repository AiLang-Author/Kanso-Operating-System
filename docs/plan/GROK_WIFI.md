# Grok brief: Wi-Fi works from Network preferences

The config file, its folder and the socket's owner described here have
changed since. See "Wi-Fi networks" in SETTINGS.md.

## The problem

On a PC with a Wi-Fi card, Network preferences shows the card, but the
"Network:" menu in its interface view is empty and joining fails.

The UI is fine. `preferences/network/InterfaceView.cpp` is Haiku's,
unchanged. It shows the menu when `BNetworkDevice::IsWireless()` is true
(sysfs: `/sys/class/net/<if>/wireless` or `phy80211`).

What is missing is underneath. `kits/network/libnetapi/NetworkDevice.cpp`
and `linux/Wpa.cpp` scan, list and join through wpa_supplicant's control
socket in `/var/run/wpa_supplicant`. That socket never exists:

- `wpa_supplicant` is not in the image. The defconfig does not select it.
- Nothing starts it.

What is already there:

- The kernel Wi-Fi stack (`linux-wifi.fragment`: cfg80211, mac80211, the
  drivers) and the iwlwifi firmware.
- `net_server` watches netlink. A link that comes up gets DHCP
  (`NetServer.cpp`, `wantDhcp && interface.HasLink()`). Association makes
  the link come up, so the address part should need no change. Check it.
- `net_server` routes `JoinNetwork` and `LeaveNetwork` to `BNetworkDevice`,
  as root.

## Part A: wpa_supplicant in the image

In `config/buildroot/configs/kanso_qemu_x86_64_defconfig`:

- Add `BR2_PACKAGE_WPA_SUPPLICANT=y`, with `_NL80211=y`, `_CLI=y`,
  `_AUTOSCAN=y`, and WPA3 (`_WPA3=y`) if this Buildroot offers it.
- Do not add D-Bus (`_DBUS` off). Kanso has no D-Bus.
- Add `BR2_PACKAGE_IW=y`, for debugging.
- Regenerate with the `kanso_qemu_x86_64_defconfig` target, then run
  `wpa_supplicant-reconfigure`. Buildroot does not rebuild a package on its
  own when its options change.

## Part B: start it

There is one supplicant per wireless interface. It runs as root.

- **Who starts it.** `net_server` starts it when `Consider(<if>)` sees a
  wireless interface. That covers boot and hotplug (a USB dongle) in one
  place. Do not add a separate service row per interface.
  - It runs `/usr/sbin/wpa_supplicant -i <if> -c /etc/wpa_supplicant/<if>.conf -D nl80211`.
  - It runs in the foreground, as a child of `net_server`, with no `-B`.
  - If the child exits while the interface is still present, start it
    again after a delay that doubles from 0.5 s up to 30 s.
  - When the interface goes away, stop the child.
- **The config file.** If `/etc/wpa_supplicant/<if>.conf` is missing,
  create it with:
  ```
  ctrl_interface=DIR=/var/run/wpa_supplicant GROUP=admin
  update_config=1
  ```
  Make it mode 0600, owned by root. It holds the saved networks' keys.
- **The socket.** It is limited to the `admin` group: the directory is
  0770, root:admin. Network preferences reads the scan list itself, as the
  signed-in account. Jailed apps never see `/var/run`. Do not make it
  readable by everyone.
- **Join.** After `ENABLE_NETWORK` succeeds, `JoinNamed` sends
  `SAVE_CONFIG`, so a joined network is still there after a reboot.
  `LeaveNetwork` sends `REMOVE_NETWORK` and then `SAVE_CONFIG`.
- **No Wi-Fi card.** Nothing changes. Wired networking is untouched.

Keep to the code style: one function per operation, and files around 2000
lines. If `NetServer.cpp` would grow past that, put the supplicant
handling in its own file, `servers/net_server/Supplicant.cpp`.

## Part C: test in QEMU without a Wi-Fi card

QEMU cannot emulate a Wi-Fi card. The kernel's `mac80211_hwsim` makes
virtual radios inside the guest instead, and they use the real
cfg80211/mac80211 stack.

1. In `linux-wifi.fragment`, add `CONFIG_MAC80211_HWSIM=m`. It is a module,
   so it costs nothing until it is loaded. Rebuild the kernel with
   `linux-reconfigure`.
2. hostapd and dnsmasq are test tools only. Build them into the dev image
   (`kanso_dev.fragment`), not the release image: `BR2_PACKAGE_HOSTAPD=y`
   and `BR2_PACKAGE_DNSMASQ=y`.
3. Write the test script `scripts/kanso-wifi-sim.sh`, run as root in the
   guest:
   - `modprobe mac80211_hwsim radios=2` makes `wlan0` and `wlan1`.
   - Move `wlan1`'s phy into a new network namespace (`ip netns add ap`,
     then `iw phy <phy1> set netns name ap`). Otherwise the kernel routes
     the traffic between the two radios locally and DHCP is not really
     tested.
   - In that namespace:
     - Start hostapd on `wlan1` with SSID `kanso-test` and WPA2-PSK
       password `kanso-test-pass`.
     - Give `wlan1` the address 10.77.0.1/24.
     - Start dnsmasq on `wlan1`, handing out 10.77.0.50 to 10.77.0.99.
   - `wlan0` stays in the main namespace, for net_server.
4. Checks. Each one needs proof: a screenshot, or command output.
   - net_server starts wpa_supplicant for `wlan0` and none for `wlan1`.
     Show the process list.
   - Network preferences: `wlan0`'s "Network:" menu lists `kanso-test`.
   - Choosing it asks for the password. With the right password, `wlan0`
     gets a 10.77.0.x address and the Deskbar network icon shows it
     connected.
   - With a wrong password, the join fails with a message, and nothing
     hangs.
   - After a guest reboot and running the script again, it reconnects
     with no password prompt (the saved config).
   - Leaving the network removes it from the config.
   - `ls -la /var/run/wpa_supplicant` is root:admin 0770.
   - A jailed app (Iceweasel) cannot see that directory.
   - The wired network in the same guest still works.
   - Run `scripts/kanso-app-smoke.sh` on Network preferences and
     NetworkStatus.

## Part D: real hardware

The owner gets a Wi-Fi PC in a few days. Leave a short checklist in this
file under "Hardware check": the steps of Part C's checks on a real access
point.

Never pass the development host's own Wi-Fi card through to a guest. It
would take it away from the host.

## Hardware check

Run this on the Wi-Fi PC when it arrives. Boot the USB stick on that
machine. Do not hand its Wi-Fi card to a virtual machine. The image
already includes the Intel firmware for the AX210 family, so this boot
needs no extra VM setup.

- Network preferences shows the card, and the "Network:" menu lists the
  access point.
- Joining asks for the password. The right password gives the interface
  an address from that network, and the Deskbar network icon shows it
  connected.
- A wrong password fails with a message, and the preferences window
  stays responsive.
- After a reboot, the network comes back with no password prompt.
- Leaving the network removes it from `/etc/wpa_supplicant/<if>.conf`.
- `ls -la /var/run/wpa_supplicant` is `root:admin` and mode `0770`.
- Iceweasel, in its jail, cannot see that directory.
- The wired network on the same boot still works.

## Rules

- Work on main only. Stage named files only.
- Commit as Ailang-author, bob@pop-os.lan, with no AI trailer.
- No D-Bus and no NetworkManager. Do not add any new daemon besides
  wpa_supplicant itself.
- Do not touch `src/haiku-upstream` or `src/linux-upstream`.
- Never weaken a jail to make something work.
- The release image gets wpa_supplicant and the hwsim module, but not
  hostapd or dnsmasq.
- The GitHub issue for this work is #5. Reference it in the commit messages (`Wi-Fi (#5): ...`), and comment on #5 with what was checked when Part C passes.
