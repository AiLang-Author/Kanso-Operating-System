#!/bin/sh
# kanso-home-setup NAME (guest: /usr/lib/kanso/kanso-home-setup)
#
# The account's home is /users/NAME, FileTree's kernel view: the same home
# Tracker shows (docs/plan/FILETREE_KERNEL_VIEW.md, K4). AOS Init runs this
# as the account each time it starts serving the account's mounts.
#
# 1. DEV MODE (kanso.dev on the kernel command line, which the QEMU
#    dev loop's run-qemu.sh passes, or `kanso-dev on`, which takes the
#    admin account's password and leaves root's marker
#    /data/kanso/dev/NAME until `kanso-dev off`): programs and their state stay on ext4
#    in /data/users/NAME: .claude, .grok, .local/bin (which needs exec;
#    /users is noexec) and any other dot entry there. The home links to
#    each one it does not already hold. THOSE LINKS BYPASS FILETREE: what
#    is behind them is plain ext4 with Unix permissions, outside the
#    catalog, its row security and its change notices. Dev mode keeps
#    that larger list. .local and .local/share are folders of the home
#    either way, so the trash, .local/share/Trash, keeps trashed
#    documents in FileTree.
# 2. COMMAND-LINE TOOLS, when dev mode is off and root's marker
#    /data/kanso/tools/NAME is present (`kanso-tools on`): only this fixed
#    list lives in /data/users/NAME, and the home holds a link to each:
#    .local/bin .cargo .rustup .npm-global go .bun .deno .nvm .grok
#    .claude .local/share/claude. The folders are made on /data when
#    missing. When the switch is off the links go and the data stays.
#    Programs in those folders run outside FileTree's permissions.
#    Documents, Downloads, Desktop and every other entry stay FileTree.
# 3. Documents left in /data/users/NAME (anything without a leading dot,
#    except the tool tree `go`) are copied into the home once, attributes
#    included, never over a name the home already has. The originals then
#    move to /data/users/NAME/.moved-to-filetree/<time>/ and stay there.
#    Downloads moves too: the browser jail binds the FileTree one now.
#    In DEV MODE only the folders every home has (Documents, Downloads and
#    so on) move. Anything else there is a developer's: source trees,
#    builds, programs. /users is noexec and their paths are in use, so
#    they stay and the home links to them. Their names go into
#    /data/users/NAME/.kept-on-data, and `kanso-dev off` does not move
#    them either.
set -u
name=${1:?account name}
case "$name" in */*|.*|"") exit 2 ;; esac
# Tests point these elsewhere; Init leaves them unset.
data=${KANSO_HOME_DATA:-/data/users}/$name
home=${KANSO_HOME_ROOT:-/users}/$name
cmdline=${KANSO_CMDLINE:-/proc/cmdline}
marker=${KANSO_DEV_DIR:-/data/kanso/dev}/$name
marker_owner=${KANSO_DEV_OWNER:-0}
tools_marker=${KANSO_TOOLS_DIR:-/data/kanso/tools}/$name
tools_owner=${KANSO_TOOLS_OWNER:-0}

# The server for this account has just started: wait for the home.
i=0
while [ ! -d "$home" ] && [ "$i" -lt 100 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -d "$home" ] || { echo "kanso-home-setup: $home is not there" >&2; exit 1; }
[ -d "$data" ] || exit 0

# DEV MODE: kanso.dev on the kernel command line, or the marker
# kanso-accounts (root) leaves for `kanso-dev on`. A marker the account
# could have made itself (not root's) does not count.
dev=0
why=""
for word in $(cat "$cmdline" 2>/dev/null); do
	[ "$word" = kanso.dev ] && dev=1 && why=kanso.dev
done
if [ "$dev" = 0 ] && [ -f "$marker" ] && [ ! -L "$marker" ] \
	&& [ "$(stat -c %u "$marker")" = "$marker_owner" ]; then
	dev=1
	why="kanso-dev on"
fi
tools=0
if [ -f "$tools_marker" ] && [ ! -L "$tools_marker" ] \
	&& [ "$(stat -c %u "$tools_marker")" = "$tools_owner" ]; then
	tools=1
fi
if [ "$dev" = 1 ]; then
	echo "kanso-home-setup: DEV MODE ($why): $home links agent state into $data; those links bypass FileTree" >&2
	# The Grok and Claude installers put their programs in .grok and
	# .local/share/claude, not .local/bin: those must be on ext4 too.
	mkdir -p "$data/.local/bin" "$data/.local/share" "$data/.grok" \
		"$data/.claude" "$data/.local/share/claude"
fi

# unlink_data FOLDER: removes the links in FOLDER that point into $data,
# the ones a dev boot made. What they point at stays.
unlink_data() {
	for link in "$1"/.[!.]* "$1"/..?* "$1"/*; do
		[ -L "$link" ] || continue
		case "$(readlink "$link")" in "$data"/*) rm "$link" ;; esac
	done
}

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

# link_one SRC DEST: DEST becomes a link to SRC when the home has no
# entry there yet. A folder the person already has stays in FileTree.
link_one() {
	if [ -e "$2" ] || [ -L "$2" ]; then
		return 0
	fi
	ln -s "$1" "$2" || echo "kanso-home-setup: cannot link $2" >&2
}

# The fixed list for `kanso-tools on`. .local and .local/share stay
# folders of the home; only their named children are links.
tools_link() {
	mkdir -p "$data/.local/bin" "$data/.cargo" "$data/.rustup" \
		"$data/.npm-global" "$data/go" "$data/.bun" "$data/.deno" \
		"$data/.nvm" "$data/.grok" "$data/.claude" \
		"$data/.local/share/claude"
	link_one "$data/.local/bin" "$home/.local/bin"
	link_one "$data/.local/share/claude" "$home/.local/share/claude"
	for base in .cargo .rustup .npm-global go .bun .deno .nvm .grok .claude; do
		link_one "$data/$base" "$home/$base"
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

real_folder "$home/.local" && real_folder "$home/.local/share" || exit 1
if [ "$dev" = 1 ]; then
	# Dot entries of /data/users/NAME, but .local, which holds .local/share/
	# Trash: trashed documents stay in FileTree. Its other entries (bin, the
	# programs' own folders under share) are links like the rest.
	for src in "$data"/.[!.]* "$data"/..?*; do
		[ -e "$src" ] || [ -L "$src" ] || continue
		base=${src##*/}
		case "$base" in .moved-to-filetree|.kept-on-data|.local) continue ;; esac
		if [ ! -e "$home/$base" ] && [ ! -L "$home/$base" ]; then
			ln -s "$src" "$home/$base" \
				|| echo "kanso-home-setup: cannot link $home/$base" >&2
		fi
	done
	link_entries "$data/.local" "$home/.local" share
	link_entries "$data/.local/share" "$home/.local/share" Trash
else
	# Drop every data link first, including ones a tools boot made, then
	# put back only the fixed list. Dev mode above does not reach here.
	unlink_data "$home"
	unlink_data "$home/.local"
	unlink_data "$home/.local/share"
	if [ "$tools" = 1 ]; then
		echo "kanso-home-setup: command-line tools on: $home links the tool folders into $data; those programs run outside FileTree's permissions" >&2
		tools_link
	fi
fi
# A trash an earlier run made on ext4, still empty, goes.
rmdir "$data/.local/share/Trash/files" "$data/.local/share/Trash/info" \
	"$data/.local/share/Trash" 2>/dev/null

# kept NAME: a developer's own folder, which stays in /data.
kept_list=$data/.kept-on-data
kept() {
	[ -f "$kept_list" ] && grep -Fqx -e "$1" "$kept_list"
}

moved=""
for src in "$data"/*; do
	[ -e "$src" ] || [ -L "$src" ] || continue
	base=${src##*/}
	# `go` is a tool tree. Turning the switch off leaves it on ext4.
	[ "$base" = go ] && continue
	if [ "$dev" = 1 ]; then
		case "$base" in
			Desktop|Documents|Downloads|Music|Pictures|Videos) ;;
			*)
				kept "$base" || printf '%s\n' "$base" >>"$kept_list"
				link_one "$src" "$home/$base"
				continue ;;
		esac
	elif kept "$base"; then
		continue
	fi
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

scan=/usr/lib/kanso/kanso-mimescan
if [ -x "$scan" ] && [ ! -f "$home/.config/kanso/.mimescan-done" ]; then
	"$scan" "$name" &
fi
exit 0
