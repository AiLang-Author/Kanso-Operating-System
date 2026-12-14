#!/bin/sh
# kanso-home-setup NAME (guest: /usr/lib/kanso/kanso-home-setup)
#
# The account's home is /users/NAME, FileTree's kernel view: the same home
# Tracker shows (docs/plan/FILETREE_KERNEL_VIEW.md, K4). AOS Init runs this
# as the account each time it starts serving the account's mounts.
#
# 1. Programs and their state stay on ext4 in /data/users/NAME: .claude,
#    .grok, .local/bin (which needs exec; /users is noexec) and any other
#    dot entry there. The home links to each one it does not already
#    hold. .local and .local/share are folders of the home, so the trash,
#    .local/share/Trash, keeps trashed documents in FileTree.
# 2. Documents left in /data/users/NAME (anything without a leading dot)
#    are copied into the home once, attributes included, never over a name
#    the home already has. The originals then move to
#    /data/users/NAME/.moved-to-filetree/<time>/ and stay there.
#    Downloads moves too: the browser jail binds the FileTree one now.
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

mkdir -p "$data/.local/bin" "$data/.local/share"

# link_entries FROM TO SKIP: a link in folder TO for each entry of FROM that
# TO does not hold already, but SKIP.
link_entries() {
	for src in "$1"/.[!.]* "$1"/..?* "$1"/*; do
		[ -e "$src" ] || [ -L "$src" ] || continue
		base=${src##*/}
		[ "$base" = "$3" ] && continue
		if [ ! -e "$2/$base" ] && [ ! -L "$2/$base" ]; then
			ln -s "$src" "$2/$base" \
				|| echo "kanso-home-setup: cannot link $2/$base" >&2
		fi
	done
}

# real_folder PATH: PATH as a folder of the home. A link this script made
# before (to /data) becomes a folder; the link only is removed.
real_folder() {
	if [ -L "$1" ]; then
		case "$(readlink "$1")" in "$data"/*) rm "$1" ;; esac
	fi
	[ -d "$1" ] || mkdir "$1"
}

# Dot entries of /data/users/NAME, but .local, which holds .local/share/
# Trash: trashed documents stay in FileTree. Its other entries (bin, the
# programs' own folders under share) are links like the rest.
for src in "$data"/.[!.]* "$data"/..?*; do
	[ -e "$src" ] || [ -L "$src" ] || continue
	base=${src##*/}
	case "$base" in .moved-to-filetree|.local) continue ;; esac
	if [ ! -e "$home/$base" ] && [ ! -L "$home/$base" ]; then
		ln -s "$src" "$home/$base" \
			|| echo "kanso-home-setup: cannot link $home/$base" >&2
	fi
done
real_folder "$home/.local" && real_folder "$home/.local/share" || exit 1
link_entries "$data/.local" "$home/.local" share
link_entries "$data/.local/share" "$home/.local/share" Trash
# A trash an earlier run made on ext4, still empty, goes.
rmdir "$data/.local/share/Trash/files" "$data/.local/share/Trash/info" \
	"$data/.local/share/Trash" 2>/dev/null

moved=""
for src in "$data"/*; do
	[ -e "$src" ] || [ -L "$src" ] || continue
	base=${src##*/}
	# Init used to bind /data/users/NAME/Downloads for the browser jail;
	# a folder still mounted waits for the next boot.
	grep -q " $src " /proc/self/mountinfo && continue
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
