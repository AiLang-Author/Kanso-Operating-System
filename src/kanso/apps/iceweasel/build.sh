#!/bin/sh
# Build Iceweasel against the Kanso sysroot. No system package installs.
# The Gecko tree and the object directory stay outside the git repo.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
REPO=$(CDPATH= cd -- "$ROOT/../../../.." && pwd)
OBJ=${ICEWEASEL_OBJ:-$HOME/kanso-wt/BROWSER-kanso}
SRC=$OBJ/src/firefox-153.5.1
DEPS=$OBJ/deps
# Two places build this. The dev machine has the SDK in ~/kanso-br. Kanso
# itself does not: there GCC 13 is /opt/kanso-gcc-13, or /usr/bin once the
# base has it, and the sysroot is a private copy so that nothing here
# installs over /.
if [ -x "$HOME/kanso-br/host/bin/pkg-config" ]; then
	NATIVE=
	BR=$HOME/kanso-br/host
	SYSROOT=$BR/x86_64-buildroot-linux-gnu/sysroot
	TARGET_LIB=$HOME/kanso-br/target/usr/lib
	GCC=$BR/bin/x86_64-buildroot-linux-gnu-gcc
	GXX=$BR/bin/x86_64-buildroot-linux-gnu-g++
else
	NATIVE=1
	BR=/usr
	SYSROOT=${ICEWEASEL_SYSROOT:-/data/build/iceweasel-sysroot}
	TARGET_LIB=$SYSROOT/usr/lib
	gccbin=${ICEWEASEL_GCC_BIN:-/opt/kanso-gcc-13/bin}
	[ -x "$gccbin/gcc" ] || gccbin=/usr/bin
	GCC=$gccbin/gcc
	GXX=$gccbin/g++
	if [ ! -e "$SYSROOT/usr/lib/libc.so" ]; then
		echo "no sysroot at $SYSROOT; set ICEWEASEL_SYSROOT" >&2
		exit 1
	fi
	# configure wants llvm-objdump. The base has none; Rust's
	# llvm-tools-preview component does.
	objdump=${ICEWEASEL_LLVM_OBJDUMP:-$(command -v llvm-objdump || true)}
	if [ -z "$objdump" ] && [ -d /data/build/sdk/rust-prebuilt ]; then
		objdump=$(find /data/build/sdk/rust-prebuilt -name llvm-objdump | head -n 1)
	fi
	if [ ! -x "$objdump" ]; then
		echo "no llvm-objdump; set ICEWEASEL_LLVM_OBJDUMP (Rust llvm-tools-preview has it)" >&2
		exit 1
	fi
	mkdir -p "$DEPS/bin"
	[ -e "$DEPS/bin/llvm-objdump" ] || ln -sf "$objdump" "$DEPS/bin/llvm-objdump"
fi
# One toolchain: GCC 13 (docs/plan/GROK_ONE_TOOLCHAIN.md). Signing refuses
# other versions, so stop here and not after a build of some hours.
gccver=$("$GCC" -dumpversion 2>/dev/null || true)
case $gccver in
13|13.*) ;;
*)
	echo "$GCC is version ${gccver:-unknown}; Iceweasel needs GCC 13" >&2
	exit 1
	;;
esac
TARBALL=$OBJ/dl/firefox-153.5.1esr.source.tar.xz
SHA=c6888848f90e7ebeacad38725b9bbbfe7c9bea7078098d47a2cf2c1ff3e18b83

if [ ! -f "$TARBALL" ]; then
	echo "missing $TARBALL" >&2
	exit 1
fi
got=$(sha256sum "$TARBALL" | awk '{print $1}')
if [ "$got" != "$SHA" ]; then
	echo "tarball sha256 is $got" >&2
	exit 1
fi

if [ ! -f "$SRC/configure.py" ]; then
	mkdir -p "$OBJ/src"
	# Piped, because busybox tar on Kanso does not read .xz.
	xz -dc "$TARBALL" | tar -C "$OBJ/src" -xf -
fi

cd "$SRC"
# A second run must not re-apply the series. Re-unpack to take a new series.
# git apply, because busybox patch on Kanso has no --fuzz. The ceiling stops
# git from finding a repository above the tree and skipping every file.
if [ ! -f "$SRC/intl/locale/linux/OSPreferences_linux.cpp" ]; then
	for p in $(grep -v '^#' "$ROOT/patches/series"); do
		GIT_CEILING_DIRECTORIES=$OBJ/src git apply "$ROOT/patches/$p" || {
			echo "patch failed: $p" >&2
			exit 1
		}
	done
fi

# Host gawk. Mach's configure scripts call it; the host only has mawk.
GAWK_SHA=f8c3486509de705192138b00ef2c00bbbdd0e84c30d5c07d23fc73a9dc4cc9cc
if [ -n "$NATIVE" ] && [ ! -x "$DEPS/bin/gawk" ] && [ -x /usr/bin/gawk ]; then
	mkdir -p "$DEPS/bin"
	ln -s /usr/bin/gawk "$DEPS/bin/gawk"
fi
if [ ! -x "$DEPS/bin/gawk" ]; then
	gawk_tar=$OBJ/dl/gawk-5.3.2.tar.xz
	if [ ! -f "$gawk_tar" ]; then
		curl -fL --retry 3 -o "$gawk_tar" https://ftp.gnu.org/gnu/gawk/gawk-5.3.2.tar.xz
	fi
	got=$(sha256sum "$gawk_tar" | awk '{print $1}')
	if [ "$got" != "$GAWK_SHA" ]; then
		echo "gawk sha256 is $got" >&2
		exit 1
	fi
	rm -rf "$OBJ/dep-src/gawk-5.3.2"
	mkdir -p "$OBJ/dep-src"
	xz -dc "$gawk_tar" | tar -C "$OBJ/dep-src" -xf -
	(
		cd "$OBJ/dep-src/gawk-5.3.2"
		./configure --prefix="$DEPS" --disable-nls
		make -j4
		make install
	)
fi

# On the dev machine nasm comes from ~/.mozbuild. Kanso has none.
NASM_SHA=1412a1c760bbd05db026b6c0d1657affd6631cd0a63cddb6f73cc6d4aa616148
if [ -n "$NATIVE" ] && [ ! -x "$DEPS/bin/nasm" ] && ! command -v nasm >/dev/null; then
	nasm_tar=$OBJ/dl/nasm-2.16.03.tar.xz
	if [ ! -f "$nasm_tar" ]; then
		curl -fL --retry 3 -o "$nasm_tar" \
			https://www.nasm.us/pub/nasm/releasebuilds/2.16.03/nasm-2.16.03.tar.xz
	fi
	got=$(sha256sum "$nasm_tar" | awk '{print $1}')
	if [ "$got" != "$NASM_SHA" ]; then
		echo "nasm sha256 is $got" >&2
		exit 1
	fi
	rm -rf "$OBJ/dep-src/nasm-2.16.03"
	mkdir -p "$OBJ/dep-src" "$DEPS/bin"
	xz -dc "$nasm_tar" | tar -C "$OBJ/dep-src" -xf -
	(
		cd "$OBJ/dep-src/nasm-2.16.03"
		CC=$GCC ./configure --prefix="$DEPS"
		make -j4 nasm
		cp nasm "$DEPS/bin/nasm"
	)
fi

# fontconfig is not in the sysroot. Install it there so pkg-config's
# sysroot prefix matches freetype and expat. fc-cache during install is
# a host-side cache and is allowed to fail.
FC_SHA=63a0658d0e06e0fa886106452b58ef04f21f58202ea02a94c39de0d3335d7c0e
if [ ! -f "$SYSROOT/usr/lib/libfontconfig.so" ]; then
	fc_tar=$OBJ/dl/fontconfig-2.15.0.tar.xz
	if [ ! -f "$fc_tar" ]; then
		curl -fL --retry 3 -o "$fc_tar" \
			https://www.freedesktop.org/software/fontconfig/release/fontconfig-2.15.0.tar.xz
	fi
	got=$(sha256sum "$fc_tar" | awk '{print $1}')
	if [ "$got" != "$FC_SHA" ]; then
		echo "fontconfig sha256 is $got" >&2
		exit 1
	fi
	rm -rf "$OBJ/dep-src/fontconfig-2.15.0"
	mkdir -p "$OBJ/dep-src"
	xz -dc "$fc_tar" | tar -C "$OBJ/dep-src" -xf -
	(
		cd "$OBJ/dep-src/fontconfig-2.15.0"
		export PATH="$BR/bin:/usr/bin:$PATH"
		export CC=$GCC
		export CXX=$GXX
		export PKG_CONFIG=$BR/bin/pkg-config
		export PKG_CONFIG_SYSROOT_DIR=$SYSROOT
		export PKG_CONFIG_LIBDIR=$SYSROOT/usr/lib/pkgconfig
		export CFLAGS="--sysroot=$SYSROOT -march=x86-64 -mtune=generic -O2"
		export CXXFLAGS="$CFLAGS"
		export LDFLAGS="--sysroot=$SYSROOT"
		./configure --prefix=/usr \
			--host=x86_64-buildroot-linux-gnu \
			--disable-docs --disable-nls --disable-rpath \
			--enable-shared --disable-static \
			--sysconfdir=/etc --localstatedir=/var
		make -j4
		make DESTDIR="$SYSROOT" install || test -f "$SYSROOT/usr/lib/libfontconfig.so"
	)
	mkdir -p "$DEPS/lib"
	cp -a "$SYSROOT/usr/lib"/libfontconfig.so* "$DEPS/lib/"
fi

# Linux gamepad and webserial include glib. The kanso toolkit is not GTK,
# so nothing else pulls glib in. Build it into the sysroot.
sysroot_cflags() {
	export PATH="$BR/bin:/usr/bin:$PATH"
	export CC=$GCC
	export CXX=$GXX
	export PKG_CONFIG=$BR/bin/pkg-config
	export PKG_CONFIG_SYSROOT_DIR=$SYSROOT
	export PKG_CONFIG_LIBDIR=$SYSROOT/usr/lib/pkgconfig
	export CFLAGS="--sysroot=$SYSROOT -march=x86-64 -mtune=generic -O2"
	export CXXFLAGS="$CFLAGS"
	export LDFLAGS="--sysroot=$SYSROOT"
}

FFI_SHA=b0dea9df23c863a7a50e825440f3ebffabd65df1497108e5d437747843895a4e
if [ ! -f "$SYSROOT/usr/lib/pkgconfig/libffi.pc" ]; then
	ffi_tar=$OBJ/dl/libffi-3.4.6.tar.gz
	if [ ! -f "$ffi_tar" ]; then
		curl -fL --retry 3 -o "$ffi_tar" \
			https://github.com/libffi/libffi/releases/download/v3.4.6/libffi-3.4.6.tar.gz
	fi
	got=$(sha256sum "$ffi_tar" | awk '{print $1}')
	if [ "$got" != "$FFI_SHA" ]; then
		echo "libffi sha256 is $got" >&2
		exit 1
	fi
	rm -rf "$OBJ/dep-src/libffi-3.4.6"
	mkdir -p "$OBJ/dep-src"
	gzip -dc "$ffi_tar" | tar -C "$OBJ/dep-src" -xf -
	(
		cd "$OBJ/dep-src/libffi-3.4.6"
		sysroot_cflags
		./configure --prefix=/usr \
			--host=x86_64-buildroot-linux-gnu \
			--disable-static --disable-docs
		make -j4
		make DESTDIR="$SYSROOT" install
	)
fi

PCRE_SHA=d34f02e113cf7193a1ebf2770d3ac527088d485d4e047ed10e5d217c6ef5de96
if [ ! -f "$SYSROOT/usr/lib/pkgconfig/libpcre2-8.pc" ]; then
	pcre_tar=$OBJ/dl/pcre2-10.44.tar.bz2
	if [ ! -f "$pcre_tar" ]; then
		curl -fL --retry 3 -o "$pcre_tar" \
			https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.44/pcre2-10.44.tar.bz2
	fi
	got=$(sha256sum "$pcre_tar" | awk '{print $1}')
	if [ "$got" != "$PCRE_SHA" ]; then
		echo "pcre2 sha256 is $got" >&2
		exit 1
	fi
	rm -rf "$OBJ/dep-src/pcre2-10.44"
	mkdir -p "$OBJ/dep-src"
	bzip2 -dc "$pcre_tar" | tar -C "$OBJ/dep-src" -xf -
	(
		cd "$OBJ/dep-src/pcre2-10.44"
		sysroot_cflags
		./configure --prefix=/usr \
			--host=x86_64-buildroot-linux-gnu \
			--enable-shared --disable-static
		make -j4
		# libpcre2-posix relinks with -L/usr/lib and the cross ld rejects it.
		# glib needs libpcre2-8 only.
		make DESTDIR="$SYSROOT" install || true
		if [ ! -f "$SYSROOT/usr/lib/libpcre2-8.so" ]; then
			echo "libpcre2-8 was not installed" >&2
			exit 1
		fi
		if [ ! -f "$SYSROOT/usr/include/pcre2.h" ]; then
			install -m 0644 src/pcre2.h "$SYSROOT/usr/include/pcre2.h"
		fi
		if [ ! -f "$SYSROOT/usr/lib/pkgconfig/libpcre2-8.pc" ]; then
			mkdir -p "$SYSROOT/usr/lib/pkgconfig"
			cat > "$SYSROOT/usr/lib/pkgconfig/libpcre2-8.pc" << 'PC'
prefix=/usr
exec_prefix=${prefix}
libdir=${prefix}/lib
includedir=${prefix}/include

Name: libpcre2-8
Description: PCRE2 8-bit library
Version: 10.44
Libs: -L${libdir} -lpcre2-8
Cflags: -I${includedir}
PC
		fi
	)
fi

GLIB_SHA=9f23a9de803c695bbfde7e37d6626b18b9a83869689dd79019bf3ae66c3e6771
if [ ! -f "$SYSROOT/usr/lib/pkgconfig/glib-2.0.pc" ]; then
	glib_tar=$OBJ/dl/glib-2.80.5.tar.xz
	if [ ! -f "$glib_tar" ]; then
		curl -fL --retry 3 -o "$glib_tar" \
			https://download.gnome.org/sources/glib/2.80/glib-2.80.5.tar.xz
	fi
	got=$(sha256sum "$glib_tar" | awk '{print $1}')
	if [ "$got" != "$GLIB_SHA" ]; then
		echo "glib sha256 is $got" >&2
		exit 1
	fi
	if ! PYTHONPATH=$DEPS/py /usr/bin/python3 -c 'import mesonbuild' 2>/dev/null; then
		/usr/bin/python3 -m pip install --target "$DEPS/py" 'meson==1.12.1'
	fi
	rm -rf "$OBJ/dep-src/glib-2.80.5"
	mkdir -p "$OBJ/dep-src"
	xz -dc "$glib_tar" | tar -C "$OBJ/dep-src" -xf -
	(
		cd "$OBJ/dep-src/glib-2.80.5"
		sysroot_cflags
		export PYTHONPATH=$DEPS/py
		/usr/bin/python3 "$DEPS/py/bin/meson" setup build \
			--prefix=/usr --libdir=lib --buildtype=release \
			--default-library=shared \
			-Dtests=false -Dinstalled_tests=false \
			-Dintrospection=disabled -Dnls=disabled \
			-Dselinux=disabled -Dlibelf=disabled \
			-Dman-pages=disabled -Ddocumentation=false \
			-Ddtrace=false -Dsystemtap=false -Dglib_debug=disabled
		ninja -C build -j4
		/usr/bin/python3 "$DEPS/py/bin/meson" install -C build --destdir "$SYSROOT"
	)
fi

mkdir -p "$DEPS/lib"
for so in \
	"$SYSROOT/usr/lib"/libfontconfig.so* \
	"$SYSROOT/usr/lib64"/libffi.so* \
	"$SYSROOT/usr/lib"/libpcre2-8.so* \
	"$SYSROOT/usr/lib"/libglib-2.0.so* \
	"$SYSROOT/usr/lib"/libgobject-2.0.so* \
	"$SYSROOT/usr/lib"/libgmodule-2.0.so* \
	"$SYSROOT/usr/lib"/libgio-2.0.so*
do
	[ -e "$so" ] || continue
	cp -a "$so" "$DEPS/lib/"
done

# /usr/bin before the oss-cad python on PATH. gawk stays first.
export PATH="$DEPS/bin:$HOME/.cargo/bin:/usr/bin:$PATH"
# The home directory on Kanso is mounted noexec, and mach runs programs from
# its state folder.
if [ -n "$NATIVE" ]; then
	export MOZBUILD_STATE_PATH=${MOZBUILD_STATE_PATH:-$OBJ/mozbuild}
fi
export MOZCONFIG=$SRC/mozconfig
export MOZ_OBJDIR=$OBJ/obj
cp "$ROOT/mozconfig" "$MOZCONFIG"
cat >> "$MOZCONFIG" << EOF
mk_add_options MOZ_OBJDIR=$MOZ_OBJDIR
ac_add_options --with-sysroot=$SYSROOT
EOF

# GCC 13 compiles and links everything that ships. Clang is still needed for
# two things that do not ship: bindgen reads C++ headers with libclang, and
# the build's own helper programs run on this machine, not on the image.
# clang is a symlink to clang-21. find -type f misses it.
clang=$(find "$HOME/.mozbuild/clang/bin" -name clang -print -quit 2>/dev/null || true)
if [ -z "$clang" ] && [ -n "$NATIVE" ]; then
	clang=/usr/bin/clang
fi
if [ ! -x "$clang" ]; then
	echo "no clang in ~/.mozbuild; run: cd $SRC && ./mach bootstrap --application-choice browser --no-system-changes" >&2
	exit 1
fi
echo "ac_add_options --with-clang-path=$clang" >> "$MOZCONFIG"
HOST_CC=${HOST_CC:-$clang}
HOST_CXX=${HOST_CXX:-${clang}++}
if [ -z "${CC:-}" ]; then
	# make does not notice a compiler change, so an object directory from
	# another compiler would end up as a mix of both.
	if [ -f "$MOZ_OBJDIR/config.status" ] &&
		! grep -q "'CC': '$GCC " "$MOZ_OBJDIR/config.status"; then
		echo "$MOZ_OBJDIR was built with another compiler." >&2
		echo "Set ICEWEASEL_OBJ to a new folder; put the tarball in its dl/." >&2
		exit 1
	fi
	CC="$GCC --sysroot=$SYSROOT"
	CXX="$GXX --sysroot=$SYSROOT"
fi
# The private sysroot can hold an older libstdc++. GCC 13's own comes first.
GCCLIB=
if [ -n "$NATIVE" ]; then
	GCCLIB="-L$(dirname "$("$GCC" -print-file-name=libstdc++.so)") "
fi

export CFLAGS="-march=x86-64 -mtune=generic"
export CXXFLAGS="-march=x86-64 -mtune=generic"
# rpath-link: programs link libxul, and ld must find the libbe and libkanso
# that libxul needs.
LDFLAGS="--sysroot=$SYSROOT $GCCLIB-L$SYSROOT/usr/lib -L$SYSROOT/usr/lib64 -L$TARGET_LIB -L$DEPS/lib -Wl,-rpath-link,$TARGET_LIB"
MEDIA=$HOME/kanso-br/build/kanso-custom/src/kanso/kits/media/libkanso_media.a
if [ -f "$MEDIA" ]; then
	# cubeb_kanso speaks the mixer socket itself and does not link this
	# archive. The widget links libbe, which does not export the media
	# kit. Nothing in the UI shim references it.
	:
fi
export PKG_CONFIG=$BR/bin/pkg-config
export PKG_CONFIG_SYSROOT_DIR=$SYSROOT
export PKG_CONFIG_LIBDIR=$DEPS/lib/pkgconfig:$SYSROOT/usr/lib/pkgconfig
export RUSTFLAGS="-C target-cpu=x86-64 -C linker=$GCC"
export CARGO_BUILD_TARGET=x86_64-unknown-linux-gnu
# Kanso headers. flat/ is <app/Application.h>. kanso/ is <kernel/OS.h>
# and <media/MediaRoster.h>.
# BINDGEN_CFLAGS is the one configure reads; Firefox overwrites
# BINDGEN_EXTRA_CLANG_ARGS. The install dir keeps libclang on GCC 13's C++
# headers and not on another GCC of this machine.
BINDGEN_CFLAGS="--target=x86_64-buildroot-linux-gnu --gcc-install-dir=$(dirname "$("$GCC" -print-libgcc-file-name)") --sysroot=$SYSROOT -I$REPO/src/kanso/libs/include/flat -I$REPO/src/kanso/libs/include/kanso"

# The compiler, linker and bindgen settings are exported here and not from this
# script: mach configures again only when mozconfig changes the environment.
# Header search for the widget. mozconfig cannot set -I after the copy
# above without another append.
cat >> "$MOZCONFIG" << EOF
export CXXFLAGS="\$CXXFLAGS -I$REPO/src/kanso/libs/include/flat -I$REPO/src/kanso/libs/include/kanso"
export CFLAGS="\$CFLAGS"
export CC="$CC"
export CXX="$CXX"
export HOST_CC="$HOST_CC"
export HOST_CXX="$HOST_CXX"
export LDFLAGS="$LDFLAGS"
export BINDGEN_CFLAGS="$BINDGEN_CFLAGS"
EOF

cd "$SRC"
if [ "${ICEWEASEL_PHASE:-build}" = configure ]; then
	./mach configure
	exit $?
fi
./mach build
exit $?
