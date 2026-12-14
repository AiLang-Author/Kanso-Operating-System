#!/bin/sh
# kanso-home-setup NAME (guest: /usr/lib/kanso/kanso-home-setup)
#
# The account's home is /users/NAME, FileTree's kernel view: the same home
# Tracker shows (docs/plan/FILETREE_KERNEL_VIEW.md, K4). AOS Init runs this
# as the account each time it starts serving the account's mounts.
#
# 1. Programs and their state stay on ext4 in /data/users/NAME: .local
#    (with .local/bin, which needs exec; /users is noexec), .claude, .grok
#    and any other dot entry there. The home links to each one it does
#    not already hold.
# 2. Documents left in /data/users/NAME (anything without a leading dot)
#    are copied into the home once, attributes included, never over a name
#    the home already has. The originals then move to
#    /data/users/NAME/.moved-to-filetree/<time>/ and stay there.
#    Downloads stays: the browser jail binds that folder.
set -u
name=${1:?account name}
case "$name" in */*|.*|"") exit 2 ;; esac
data=/data/users/$name
home=/users/$name

# The server for this account has just started: wait for the home.
i=0
while [ ! -d "$home" ] && [ "$i" -lt 100 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -d "$home" ] || { echo "kanso-home-setup: $home is not there" >&2; exit 1; }
[ -d "$data" ] || exit 0

mkdir -p "$data/.local/bin"

for src in "$data"/.[!.]* "$data"/..?*; do
	[ -e "$src" ] || [ -L "$src" ] || continue
	base=${src##*/}
	[ "$base" = .moved-to-filetree ] && continue
	if [ ! -e "$home/$base" ] && [ ! -L "$home/$base" ]; then
		ln -s "$src" "$home/$base" \
			|| echo "kanso-home-setup: cannot link $home/$base" >&2
	fi
done

moved=""
for src in "$data"/*; do
	[ -e "$src" ] || [ -L "$src" ] || continue
	base=${src##*/}
	[ "$base" = Downloads ] && continue
	# --update=none: a name the home already has keeps the home's version
	# (the original stays in the moved folder) and is not an error, as
	# -n is in coreutils 9.3.
	if ! cp -RP --update=none --preserve=mode,timestamps,xattr "$src" "$home/"; then
		echo "kanso-home-setup: copying $src failed; it stays where it is" >&2
		continue
	fi
	if [ -z "$moved" ]; then
		moved=$data/.moved-to-filetree/$(date +%Y%m%d-%H%M%S)
		mkdir -p "$moved" || exit 1
	fi
	mv "$src" "$moved/" || echo "kanso-home-setup: cannot move $src aside" >&2
done
[ -n "$moved" ] && echo "kanso-home-setup: documents moved into $home; originals in $moved"
exit 0
