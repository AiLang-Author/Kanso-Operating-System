#!/bin/sh
# Give every account the sample songs that ship in the image: Mr Circuit's
# stems and the remix stems, with the lyrics. They are two songs, so each gets
# a folder of its own in ~/MediaWerks/Stems, where MediaWerks lists them for
# drag and drop. Both are also linked into ~/Music.
# The home folder is in the VFS: each entry is written with copyattr, as
# web_and_mail.sh does. Nothing happens on an image without the media.
# This script exits 0 either way. first_login stops if a script fails.
set -u

media=/usr/share/kanso/media/Mr\ Circuit
[ -d "$media" ] || exit 0
command -v copyattr >/dev/null 2>&1 || exit 0
home=$(finddir B_USER_DIRECTORY 2>/dev/null) || exit 0
[ -n "$home" ] || exit 0

tmp=$(mktemp -d /tmp/kanso-media.XXXXXX) || exit 0
# The link goes into the folder if it exists, or the folder is made with it.
link_into() {  # link_into FOLDER-UNDER-HOME NAME TARGET
	[ -d "$3" ] || return 0
	mkdir -p "$tmp/$1"
	ln -s "$3" "$tmp/$1/$2"
	if [ -d "$home/$1" ]; then
		copyattr -d "$tmp/$1/$2" "$home/$1/$2" >/dev/null 2>&1 || true
	else
		top=${1%%/*}
		copyattr -d -r "$tmp/$top" "$home/$top" >/dev/null 2>&1 || true
	fi
}
link_into MediaWerks/Stems "Mr Circuit" "$media/Stems"
link_into MediaWerks/Stems "Mr Circuit Remix" "$media/Remix Stems"
link_into Music "Mr Circuit" "$media"
rm -rf "$tmp"
exit 0
