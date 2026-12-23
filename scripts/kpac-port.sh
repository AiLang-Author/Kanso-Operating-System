#!/bin/sh
# Build one Kanso-Ports recipe into an unsigned .kpac and a source tarball.
#
# usage: kpac-port.sh <category>/<port>
#
# The port directory holds a HaikuPorts-style .recipe (source URL, checksum,
# license, summary) and a kanso.build file. kanso.build is a shell fragment
# that defines kanso_build and kanso_install. This script does not sign.
set -eu

if [ "${1:-}" = "" ] || [ "$1" = "-h" ] || [ "$1" = "--help" ]; then
	echo "usage: $0 <category>/<port>" >&2
	exit 2
fi

spec=$1
case "$spec" in
*/*/*|-*|/*|*..*) echo "kpac-port: bad port spec: $spec" >&2; exit 2 ;;
esac
category=${spec%%/*}
port=${spec#*/}
case "$category" in ""|*[!A-Za-z0-9_-]*) echo "kpac-port: bad category" >&2; exit 2 ;; esac
case "$port" in ""|*[!A-Za-z0-9_+.-]*) echo "kpac-port: bad port name" >&2; exit 2 ;; esac

ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
PORTS=${KANSO_PORTS_DIR:-$HOME/Kanso-Ports}
OUT=${KANSO_KPAC_OUT:-$HOME/kanso-kpac-out}
BR=${KANSO_BR_OUT:-$HOME/kanso-br}
TOOL=${KANSO_TOOLCHAIN:-$BR/host/bin}
TRIPLE=${KANSO_TRIPLE:-x86_64-buildroot-linux-gnu}
SYSROOT=${KANSO_SYSROOT:-$BR/host/$TRIPLE/sysroot}
IMAGE=${KANSO_IMAGE:-$BR/target}
KPAC=${KANSO_KPAC:-$ROOT/build/src/kanso/tools/kpac/kpac}
JOBS=${KANSO_JOBS:-$(nproc)}

portdir=$PORTS/$category/$port
[ -d "$portdir" ] || { echo "kpac-port: no directory $portdir" >&2; exit 1; }
[ -x "$KPAC" ] || { echo "kpac-port: kpac is not built at $KPAC" >&2; exit 1; }
[ -x "$TOOL/$TRIPLE-gcc" ] || { echo "kpac-port: no toolchain $TOOL/$TRIPLE-gcc" >&2; exit 1; }
[ -f "$portdir/kanso.build" ] || { echo "kpac-port: $portdir/kanso.build is missing" >&2; exit 1; }

recipe=$(find "$portdir" -maxdepth 1 -name '*.recipe' | sort | tail -1)
[ -n "$recipe" ] || { echo "kpac-port: no recipe in $portdir" >&2; exit 1; }
base=$(basename "$recipe" .recipe)
name=${base%%-*}
version=${base#*-}
[ "$name" = "$port" ] || { echo "kpac-port: recipe $base does not match $port" >&2; exit 1; }
[ -n "$version" ] && [ "$version" != "$base" ] || { echo "kpac-port: recipe name needs a version" >&2; exit 1; }

parsed=$OUT/work/$name-$version.env
mkdir -p "$OUT/work" "$OUT/cache"
python3 - "$recipe" "$version" "$parsed" << 'PY'
import pathlib, re, shlex, sys
recipe, version, dest = sys.argv[1:]
text = pathlib.Path(recipe).read_text()
text = text.replace("\\\n", " ")
text = text.replace("$portVersion", version)
def grab(key):
    m = re.search(r'(?m)^' + key + r'="([^"]*)"', text)
    if not m:
        m = re.search(r"(?m)^" + key + r"='([^']*)'", text)
    return m.group(1).strip() if m else ""
summary = " ".join(grab("SUMMARY").split())
url = grab("SOURCE_URI").split()
sha = grab("CHECKSUM_SHA256").split()
if not summary or not url or not sha:
    sys.exit("recipe is missing SUMMARY, SOURCE_URI, or CHECKSUM_SHA256")
vals = {
    "PORT_SUMMARY": summary,
    "PORT_URL": url[0],
    "PORT_SHA": sha[0],
    "PORT_LICENSE": grab("LICENSE"),
    "PORT_HOME": grab("HOMEPAGE"),
}
pathlib.Path(dest).write_text("".join(
    f"{k}={shlex.quote(v)}\n" for k, v in vals.items()))
PY
# shellcheck disable=SC1090
. "$parsed"

case "$PORT_SHA" in
*[!0-9a-fA-F]*|"") echo "kpac-port: bad checksum" >&2; exit 1 ;;
esac

archive=$OUT/cache/$name-$version-$(basename "$PORT_URL")
if [ ! -f "$archive" ] || ! printf '%s  %s\n' "$PORT_SHA" "$archive" | sha256sum -c - >/dev/null 2>&1; then
	echo "kpac-port: downloading $PORT_URL"
	rm -f "$archive.part"
	curl -fL --retry 3 --retry-delay 2 -o "$archive.part" "$PORT_URL"
	mv "$archive.part" "$archive"
fi
printf '%s  %s\n' "$PORT_SHA" "$archive" | sha256sum -c -

work=$OUT/work/$name-$version
rm -rf "$work"
mkdir -p "$work/pristine" "$work/build" "$work/stage" "$work/srcpack"
tar -xf "$archive" -C "$work/pristine"
tops=$(find "$work/pristine" -mindepth 1 -maxdepth 1 | wc -l)
if [ "$tops" -ne 1 ]; then
	mkdir -p "$work/wrap/$name-$version"
	find "$work/pristine" -mindepth 1 -maxdepth 1 -exec mv {} "$work/wrap/$name-$version/" \;
	rm -rf "$work/pristine"
	mv "$work/wrap" "$work/pristine"
fi
src0=$(find "$work/pristine" -mindepth 1 -maxdepth 1)
srcname=$(basename "$src0")

# Published source is the upstream tree plus the recipe and patches.
# The build tree is a separate copy, so the tarball stays pristine.
cp -a "$portdir/$name-$version.recipe" "$work/srcpack/" 2>/dev/null || cp -a "$recipe" "$work/srcpack/"
cp -a "$portdir/kanso.build" "$work/srcpack/"
mkdir -p "$work/srcpack/patches"
find "$portdir" -maxdepth 1 -name '*.patch' -exec cp -a {} "$work/srcpack/patches/" \;
# The tarball root is the upstream directory name, with kanso/ beside the source.
mkdir -p "$work/srcpack/root"
cp -a "$src0" "$work/srcpack/root/$srcname"
mkdir -p "$work/srcpack/root/$srcname/kanso"
cp -a "$work/srcpack/"*.recipe "$work/srcpack/root/$srcname/kanso/" 
cp -a "$work/srcpack/kanso.build" "$work/srcpack/root/$srcname/kanso/"
if [ -n "$(find "$work/srcpack/patches" -name '*.patch' -print -quit)" ]; then
	cp -a "$work/srcpack/patches" "$work/srcpack/root/$srcname/kanso/patches"
fi
if [ -d "$portdir/licenses" ]; then
	cp -a "$portdir/licenses" "$work/srcpack/root/$srcname/kanso/licenses"
fi
wave=wave1
net=no
section=
menu=
kanso_build() { echo "kpac-port: kanso.build defines no kanso_build" >&2; exit 1; }
kanso_install() { echo "kpac-port: kanso.build defines no kanso_install" >&2; exit 1; }
# shellcheck disable=SC1091
. "$portdir/kanso.build"
case "$net" in
yes|no) ;;
*) echo "kpac-port: kanso.build net must be yes or no" >&2; exit 1 ;;
esac
case "$section" in
""|internet|media|productivity|system|applets|preferences|demos) ;;
*) echo "kpac-port: bad section '$section'" >&2; exit 1 ;;
esac
case "$wave" in
*[!A-Za-z0-9_-]*|"") echo "kpac-port: bad wave name" >&2; exit 1 ;;
esac

mkdir -p "$OUT/$wave"
srctar=$OUT/$wave/$name-$version-src.tar.gz
tar -C "$work/srcpack/root" -czf "$srctar" "$srcname"

cp -a "$src0" "$work/build/src"
find "$portdir" -maxdepth 1 -name '*.patch' | sort > "$work/patches.txt"
while read -r p; do
	[ -n "$p" ] || continue
	echo "kpac-port: applying $(basename "$p")"
	patch -d "$work/build/src" -p1 --forward --batch < "$p"
done < "$work/patches.txt"

export STAGE=$work/stage
export CC=$TOOL/$TRIPLE-gcc
export CXX=$TOOL/$TRIPLE-g++
export AR=$TOOL/$TRIPLE-ar
export RANLIB=$TOOL/$TRIPLE-ranlib
export STRIP=$TOOL/$TRIPLE-strip
export SYSROOT TRIPLE JOBS
export CFLAGS=${CFLAGS:---sysroot=$SYSROOT}
export CXXFLAGS=${CXXFLAGS:---sysroot=$SYSROOT}
export LDFLAGS=${LDFLAGS:---sysroot=$SYSROOT}
export PKG_CONFIG_SYSROOT_DIR=$SYSROOT
export PKG_CONFIG_LIBDIR=$SYSROOT/usr/lib/pkgconfig:$SYSROOT/usr/share/pkgconfig
export PKG_CONFIG_PATH=$SYSROOT/usr/lib/pkgconfig
# ~/.cargo/bin before the Buildroot host bin: that tree has an older cargo.
export PATH=$HOME/.cargo/bin:$HOME/.local/kanso-go/bin:$TOOL:$PATH
export CGO_ENABLED=${CGO_ENABLED:-0}
export GOFLAGS=${GOFLAGS:--trimpath}

echo "kpac-port: building $name $version"
( cd "$work/build/src" && kanso_build && kanso_install )

# Drop setuid bits. A store command is never setuid.
find "$STAGE" -type f -perm /6000 -exec chmod a-s {} \;
# sbin tools become ordinary PATH commands. They still run as the user.
mkdir -p "$STAGE/usr/bin"
for dir in "$STAGE/sbin" "$STAGE/usr/sbin"; do
	[ -d "$dir" ] || continue
	find "$dir" -maxdepth 1 -type f -perm -0100 | while read -r f; do
		base=$(basename "$f")
		if [ ! -e "$STAGE/usr/bin/$base" ]; then
			mv "$f" "$STAGE/usr/bin/$base"
		fi
	done
done
for dir in "$STAGE/usr/bin" "$STAGE/bin"; do
	[ -d "$dir" ] || continue
	find "$dir" -maxdepth 1 -type f -perm -0100 -exec chmod 0755 {} \;
done

# Shared libraries the base image does not already have. A library a
# library package provides is not copied: kpac-deps records the requirement.
REPO=${KANSO_REPO_PROVIDES:-}
repo_has() {
	lib=$1
	[ -n "$REPO" ] && [ -f "$REPO" ] || return 1
	awk -v name="$lib" '
		BEGIN { found = 0 }
		/^#/ || NF == 0 { next }
		{
			n = split($0, f, /[ \t]+/)
			if (f[1] ~ /^so:/ && f[1] == "so:" name) { found = 1 }
			if (f[1] == "provides") {
				for (i = 2; i <= n; i++)
					if (f[i] == "so:" name) found = 1
			}
		}
		END { exit found ? 0 : 1 }
	' "$REPO"
}
bundled=0
need_copy() {
	lib=$1
	if repo_has "$lib"; then
		return 1
	fi
	for dir in "$IMAGE/lib" "$IMAGE/usr/lib" "$IMAGE/lib64" "$IMAGE/usr/lib64" \
		"$STAGE/lib" "$STAGE/usr/lib"; do
		if [ -e "$dir/$lib" ]; then
			return 1
		fi
	done
	return 0
}
find_lib() {
	lib=$1
	for dir in "$SYSROOT/lib" "$SYSROOT/usr/lib" "$SYSROOT/lib64" "$SYSROOT/usr/lib64" \
		"$STAGE/lib" "$STAGE/usr/lib"; do
		if [ -e "$dir/$lib" ]; then
			echo "$dir/$lib"
			return 0
		fi
	done
	return 1
}
copy_lib() {
	lib=$1
	src=$(find_lib "$lib") || { echo "kpac-port: missing library $lib" >&2; exit 1; }
	mkdir -p "$STAGE/usr/lib"
	if [ -L "$src" ]; then
		target=$(readlink "$src")
		ln -sfn "$target" "$STAGE/usr/lib/$lib"
		case "$target" in
		/*) echo "kpac-port: $lib points outside the library dir" >&2; exit 1 ;;
		*) copy_lib "$(basename "$target")" ;;
		esac
	else
		cp -a "$src" "$STAGE/usr/lib/$lib"
	fi
	bundled=1
}
# Walk NEEDED until every library is in the image or staged.
# A new library can name another one, so repeat.
pass=0
while [ "$pass" -lt 8 ]; do
	pass=$((pass + 1))
	found=0
	# readelf prints "Shared library: [libfoo.so.1]"
	find "$STAGE" -type f -print | while read -r f; do
		"$TOOL/$TRIPLE-readelf" -d "$f" 2>/dev/null | sed -n 's/.*Shared library: \[\([^]]*\)\].*/\1/p'
	done | sort -u | while read -r lib; do
		[ -n "$lib" ] || continue
		if need_copy "$lib"; then
			echo "$lib"
		fi
	done > "$work/need.txt"
	if [ ! -s "$work/need.txt" ]; then
		break
	fi
	while read -r lib; do
		# In the image already? need_copy was true, so it is not.
		echo "kpac-port: bundling $lib"
		copy_lib "$lib"
		found=1
	done < "$work/need.txt"
	[ "$found" -eq 1 ] || break
done

if [ "$bundled" -eq 1 ]; then
	# The runner execs the command from its ext4 copy. $ORIGIN/../lib is
	# that package directory's lib, which activate publishes next to it.
	if ! command -v patchelf >/dev/null 2>&1; then
		echo "kpac-port: bundled a library but patchelf is not installed" >&2
		exit 1
	fi
	for dir in "$STAGE/usr/bin" "$STAGE/bin"; do
		[ -d "$dir" ] || continue
		find "$dir" -maxdepth 1 -type f | while read -r f; do
			if "$TOOL/$TRIPLE-readelf" -d "$f" 2>/dev/null | grep -q 'Shared library:'; then
				patchelf --set-rpath '$ORIGIN/../lib' "$f"
			fi
		done
	done
fi

# Strip executables. Leave scripts alone.
find "$STAGE" -type f -perm -0100 | while read -r f; do
	if "$TOOL/$TRIPLE-readelf" -h "$f" >/dev/null 2>&1; then
		"$STRIP" --strip-unneeded "$f" || true
	fi
done

cmds=0
for dir in "$STAGE/usr/bin" "$STAGE/bin"; do
	[ -d "$dir" ] || continue
	find "$dir" -maxdepth 1 -type f -perm -0100 | while read -r f; do
		cmds=1
		echo "kpac-port: command $(basename "$f")"
	done
done
found_cmd=0
for dir in "$STAGE/usr/bin" "$STAGE/bin"; do
	[ -d "$dir" ] || continue
	if find "$dir" -maxdepth 1 -type f -perm -0100 | grep -q .; then
		found_cmd=1
	fi
done
[ "$found_cmd" -eq 1 ] || { echo "kpac-port: install produced no command" >&2; exit 1; }

meta=$work/meta
{
	printf 'name %s\n' "$name"
	printf 'version %s\n' "$version"
	printf 'architecture x86_64\n'
	printf 'summary %s\n' "$PORT_SUMMARY"
	if [ -n "$section" ]; then
		# Map short names to Deskbar display names.
		case "$section" in
		internet) full="Internet & Networking" ;;
		media)    full="Graphics & Media" ;;
		productivity) full="Productivity" ;;
		system)   full="System" ;;
		applets)  full="Desktop applets" ;;
		preferences) full="Preferences" ;;
		demos)    full="Demos" ;;
		esac
		printf 'kind gui\n'
		bin=${menu:-$(basename "$(find "$STAGE/usr/bin" -maxdepth 1 -type f -perm -0100 | head -1)")}
		printf 'applet\t%s\t%s\t/usr/bin/%s\n' "$full" "$bin" "$bin"
	else
		printf 'kind cli\n'
	fi
	printf 'net %s\n' "$net"
	printf 'provides %s = %s\n' "$name" "$version"
	printf 'requires kanso_base >= 2026.4\n'
} > "$meta"

# Bundles land in usr/lib and stay private. Public provides are only for
# a library that is not under that directory. KANSO_REPO_PROVIDES names
# the libraries a library package already provides, so those are required
# instead of copied.
set -- --stage "$STAGE" --append "$meta" \
	--private-dir usr/lib --readelf "$TOOL/$TRIPLE-readelf"
if [ -n "$REPO" ]; then
	set -- "$@" --repo-provides "$REPO"
fi
"$ROOT/scripts/kpac-deps.sh" "$@"

kpac=$OUT/$wave/$name-$version-x86_64.kpac
rm -f "$kpac"
"$KPAC" create --stage "$STAGE" --meta "$meta" --output "$kpac"
"$KPAC" info "$kpac" | head -20
echo "kpac-port: $kpac"
echo "kpac-port: $srctar"
ls -l "$kpac" "$srctar"
