#!/bin/sh
# Kanso's data/system/boot/first_login/default_deskbar_items.sh with Kanso
# paths. Runs once per user (kanso-first-login).

# ProcessController, NetworkStatus, PowerStatus and the volume control in Deskbar
/usr/bin/ProcessController -deskbar
/usr/bin/NetworkStatus --deskbar
# PowerStatus only where there is a battery to show; desktops have none.
for supply in /sys/class/power_supply/*; do
	if [ "$(cat "$supply/type" 2>/dev/null)" = "Battery" ]; then
		/usr/bin/PowerStatus --deskbar
		break
	fi
done
# The volume control needs the media server; without it desklink shows an error.
# Deskbar has not always answered the add: the wait is limited.
if [ -x /usr/bin/media_server ]; then
	timeout 15 /usr/bin/desklink --add-volume
fi

# KeymapSwitcher for certain locales, once it and locale(1) are ported.
if [ -x /usr/bin/KeymapSwitcher ] && command -v locale >/dev/null 2>&1; then
	case "$(locale -l)" in
		ru|uk|be) /usr/bin/KeymapSwitcher --deskbar ;;
	esac
fi
