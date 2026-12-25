#!/bin/sh
# Buildroot post-build hook. $1 = target dir.
# Installs the host user's SSH public keys so `ssh -p 2223 root@127.0.0.1`
# works with key auth (root has no password; dropbear refuses empty passwords).
set -e
TARGET_DIR="$1"

# KANSO_SSH_PUBKEY set means a release build: that one file is the only
# key, and a path that is not a file means no key at all. The live ISO's
# squashfs is this target, so a release must not pick up ~/.ssh.
keys=""
if [ -n "${KANSO_SSH_PUBKEY:-}" ]; then
	[ -f "$KANSO_SSH_PUBKEY" ] && keys="$KANSO_SSH_PUBKEY"
else
	for k in "$HOME/.ssh/id_ed25519.pub" "$HOME/.ssh/id_ecdsa.pub" "$HOME/.ssh/id_rsa.pub"; do
		[ -f "$k" ] && keys="$keys $k"
	done
fi

# Buildroot makes /etc/dropbear a symlink to /var/run/dropbear. AOS Init mounts
# a fresh tmpfs on /run, so the target is gone and dropbear can't write host
# keys: every connection is dropped. A real directory on the (rw) rootfs fixes
# that and keeps host keys across boots.
if [ -L "$TARGET_DIR/etc/dropbear" ]; then
	rm "$TARGET_DIR/etc/dropbear"
fi
install -d -m 0700 "$TARGET_DIR/etc/dropbear"

# The OS release is Kanso's, not Buildroot's. The App Store sends VERSION_ID
# to kansoos.com, and packages require kanso_base >= this version, so
# Buildroot's own 2024.02 gets an empty catalog. kpac-publish.sh holds the
# same number.
cat > "$TARGET_DIR/usr/lib/os-release" <<'EOF'
NAME="Kanso OS"
VERSION="2026.4"
ID=kanso
VERSION_ID=2026.4
PRETTY_NAME="Kanso OS 2026.4"
HOME_URL="https://kansoos.com"
EOF
# The commit a release build came from (kanso-release.sh); "dev" otherwise.
printf 'BUILD_ID=%s\n' "${KANSO_BUILD_ID:-dev}" >>"$TARGET_DIR/usr/lib/os-release"
ln -sf ../usr/lib/os-release "$TARGET_DIR/etc/os-release"

# Scratch that outlives a reboot (vim swap files, git, python). /tmp is a
# tmpfs; /var/tmp is a sticky folder on the root filesystem.
install -d -m 1777 "$TARGET_DIR/var/tmp"
# Command-line store packages. The directory is on PATH. The programs
# themselves are linked here when a kind cli package is installed.
install -d -m 0755 "$TARGET_DIR/pkg" "$TARGET_DIR/pkg/bin" \
	"$TARGET_DIR/var/lib/kanso/cli" "$TARGET_DIR/var/lib/kanso/cli/index"

if [ -n "$keys" ]; then
	install -d -m 0700 "$TARGET_DIR/root/.ssh"
	# shellcheck disable=SC2086
	cat $keys >"$TARGET_DIR/root/.ssh/authorized_keys"
	chmod 0600 "$TARGET_DIR/root/.ssh/authorized_keys"
else
	# A key left in target/ by an earlier build goes too.
	rm -f "$TARGET_DIR/root/.ssh/authorized_keys"
	echo "post-build: no SSH public key; SSH into the guest won't work" >&2
fi

# The USB post-image reads this one file. It is not the QEMU authorized_keys
# (those stay every key above) and it is never committed.
usb_key=${KANSO_SSH_PUBKEY:-$HOME/.ssh/id_ed25519.pub}
if [ -n "${BINARIES_DIR:-}" ]; then
	rm -f "$BINARIES_DIR/kanso-usb.pub"
	if [ -f "$usb_key" ]; then
		cp "$usb_key" "$BINARIES_DIR/kanso-usb.pub"
		chmod 0644 "$BINARIES_DIR/kanso-usb.pub"
	fi
fi

# The lean image has no native gcc, so this block does not run there.
# target-finalize has already deleted headers, *.a, and *.cmake.
if [ -e "$TARGET_DIR/usr/bin/gcc" ]; then
	OUT=$(CDPATH= cd -- "$TARGET_DIR/.." && pwd)
	HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
	ROOT=$(CDPATH= cd -- "$HERE/../../../../.." && pwd)
	STAGING=""
	for d in "$OUT"/host/*/sysroot; do
		if [ -d "$d/usr/include" ]; then
			STAGING=$d
			break
		fi
	done
	if [ -z "$STAGING" ]; then
		echo "post-build: staging sysroot missing; cannot restore the SDK" >&2
		exit 1
	fi

	mkdir -p "$TARGET_DIR/usr/include/c++" "$TARGET_DIR/usr/include/kanso" \
		"$TARGET_DIR/usr/lib/cmake/Kanso" "$TARGET_DIR/usr/lib/pkgconfig" \
		"$TARGET_DIR/usr/share/aclocal" "$TARGET_DIR/usr/share/kanso"
	cp -a "$STAGING/usr/include/." "$TARGET_DIR/usr/include/"
	rsync -a --copy-links \
		"$ROOT/src/kanso/libs/include/flat/" \
		"$TARGET_DIR/usr/include/kanso/"
	for d in "$OUT"/host/*/include/c++; do
		if [ -d "$d" ]; then
			cp -a "$d/." "$TARGET_DIR/usr/include/c++/"
			break
		fi
	done
	for d in "$OUT"/host/lib/gcc/*/*; do
		if [ -f "$d/libgcc.a" ]; then
			triple=$(basename "$(dirname "$d")")
			mkdir -p "$TARGET_DIR/usr/lib/gcc/$triple"
			cp -a "$d" "$TARGET_DIR/usr/lib/gcc/$triple/"
			break
		fi
	done
	for f in "$STAGING"/usr/lib/*_nonshared.a; do
		if [ -f "$f" ]; then
			cp -a "$f" "$TARGET_DIR/usr/lib/"
		fi
	done
	# glibc 2.34 folded libpthread, librt, libdl, libutil and libanl into
	# libc. The leftovers are 8-byte archives, and -lpthread needs them.
	# target-finalize has already deleted every *.a.
	for f in "$STAGING"/usr/lib/*.a; do
		if [ -f "$f" ] && [ "$(stat -c %s "$f")" -lt 64 ]; then
			cp -a "$f" "$TARGET_DIR/usr/lib/"
		fi
	done
	# libcrypt is shipped as libcrypt.so.1. -lcrypt needs the unversioned
	# name, and target-finalize does not keep that symlink.
	if [ -e "$TARGET_DIR/lib/libcrypt.so.1" ] && [ ! -e "$TARGET_DIR/usr/lib/libcrypt.so" ]; then
		ln -sfn ../../lib/libcrypt.so.1 "$TARGET_DIR/usr/lib/libcrypt.so"
	fi
	for f in "$STAGING"/usr/lib/libgtest*.a "$STAGING"/usr/lib/libgmock*.a; do
		if [ -f "$f" ]; then
			cp -a "$f" "$TARGET_DIR/usr/lib/"
		fi
	done
	if [ -d "$STAGING/usr/lib/cmake" ]; then
		cp -a "$STAGING/usr/lib/cmake/." "$TARGET_DIR/usr/lib/cmake/"
	fi
	if [ -d "$STAGING/usr/lib/pkgconfig" ]; then
		cp -a "$STAGING/usr/lib/pkgconfig/." "$TARGET_DIR/usr/lib/pkgconfig/"
	fi
	if [ -d "$STAGING/usr/share/aclocal" ]; then
		cp -a "$STAGING/usr/share/aclocal/." "$TARGET_DIR/usr/share/aclocal/"
	fi
	if [ ! -e "$TARGET_DIR/usr/lib/libstdc++.so" ]; then
		ln -s libstdc++.so.6 "$TARGET_DIR/usr/lib/libstdc++.so"
	fi
	install -m 0644 "${BR2_EXTERNAL_KANSO_SDK_PATH:?}/package/kanso-sdk/KansoConfig.cmake" \
		"$TARGET_DIR/usr/lib/cmake/Kanso/KansoConfig.cmake"
	install -m 0644 "${BR2_EXTERNAL_KANSO_SDK_PATH:?}/package/kanso-sdk/kanso-sdk.cmake" \
		"$TARGET_DIR/usr/share/kanso/kanso-sdk.cmake"
	install -m 0755 "$ROOT/scripts/kanso-jobs" \
		"$TARGET_DIR/usr/lib/kanso/kanso-jobs"

	cmake_src=""
	for d in "$OUT"/build/cmake-*; do
		if [ -f "$d/cmake_install.cmake" ]; then
			cmake_src=$d
			break
		fi
	done
	if [ -z "$cmake_src" ] || [ ! -x /usr/bin/cmake ]; then
		echo "post-build: cannot replay cmake_install.cmake" >&2
		exit 1
	fi
	(
		cd "$cmake_src" && DESTDIR="$TARGET_DIR" /usr/bin/cmake -P cmake_install.cmake
	)
	rm -rf "$TARGET_DIR"/usr/share/cmake-*/completions \
		"$TARGET_DIR"/usr/share/cmake-*/editors \
		"$TARGET_DIR"/usr/share/cmake-*/Help
	if [ -e "$TARGET_DIR/usr/bin/cmake" ] && [ ! -e "$TARGET_DIR/usr/bin/cmake.kanso" ]; then
		mv "$TARGET_DIR/usr/bin/cmake" "$TARGET_DIR/usr/bin/cmake.kanso"
	fi
	if [ -e "$TARGET_DIR/usr/bin/cmake.kanso" ]; then
		install -m 0755 "${BR2_EXTERNAL_KANSO_SDK_PATH:?}/package/kanso-sdk/wrap-cmake" \
			"$TARGET_DIR/usr/bin/cmake"
	fi

	for f in "$TARGET_DIR"/usr/bin/auto* "$TARGET_DIR"/usr/bin/aclocal \
		"$TARGET_DIR"/usr/bin/automake "$TARGET_DIR"/usr/bin/libtool \
		"$TARGET_DIR"/usr/share/autoconf/autom4te.cfg; do
		if [ -f "$f" ]; then
			sed -i \
				-e 's|^#!/.*/perl|#!/usr/bin/perl|' \
				-e 's|^#!/.*/m4|#!/usr/bin/m4|' \
				"$f"
		fi
	done
fi

# Buildroot does not reinstall a package when its options change. A
# linux-firmware built before the GPU options were on leaves no GPU firmware,
# and amdgpu then fails and takes the firmware framebuffer with it (no
# desktop). Fail the build instead.
for fw in AMDGPU:amdgpu RADEON:radeon I915:i915; do
	opt=${fw%%:*}; dir=${fw#*:}
	if grep -q "^BR2_PACKAGE_LINUX_FIRMWARE_$opt=y" "${BR2_CONFIG:?}" &&
		[ ! -d "$TARGET_DIR/lib/firmware/$dir" ]; then
		echo "post-build: GPU firmware $dir is enabled but missing;" \
			"run linux-firmware-reinstall" >&2
		exit 1
	fi
done

# DNS: net_server (Kanso's DHCP client) writes the system settings copy,
# /etc/kanso/network/resolv.conf. glibc reads /etc/resolv.conf, which the
# buildroot skeleton points at an empty /tmp file. Point it at net_server's.
# udhcpc (images without net_server) writes through the same link.
mkdir -p "$TARGET_DIR/etc/kanso/network"
ln -sfn kanso/network/resolv.conf "$TARGET_DIR/etc/resolv.conf"

# BR2_PACKAGE_POSTGRESQL does not build contrib, and there is no
# BR2_PACKAGE_POSTGRESQL_PGCRYPTO symbol. postgresql-full would install
# every contrib module and the documentation. Build only pgcrypto from
# the postgresql tree already configured in this output directory.
# The VFS user seed calls gen_salt from that module.
pg_src=""
for d in "$(dirname "$TARGET_DIR")"/build/postgresql-*/contrib/pgcrypto; do
	if [ -f "$d/Makefile" ]; then
		pg_src=$d
	fi
done
if [ -n "$pg_src" ]; then
	# The server is built without --with-openssl, so contrib's filter of
	# $(LIBS) does not add -lcrypto, and the module still calls EVP_*.
	# The guest has libcrypto. Link it explicitly or CREATE EXTENSION fails.
	# Remove the .so first: make will not relink when only SHLIB_LINK changes.
	rm -f "$pg_src/pgcrypto.so"
	make -C "$pg_src" SHLIB_LINK="-lcrypto" -j"$(nproc)"
	make -C "$pg_src" SHLIB_LINK="-lcrypto" DESTDIR="$TARGET_DIR" install
else
	echo "post-build: postgresql contrib/pgcrypto tree not found;" \
		"gen_salt will fail on the guest" >&2
	exit 1
fi

# User binutils belong to the kanso-sdk package. The dynamic linker
# stays at /lib/ld-linux-x86-64.so.2. The lean image has no gcc, so
# this is outside the SDK restore block above.
for tool in addr2line ar as c++filt elfedit gprof ld ld.bfd nm \
	objcopy objdump ranlib readelf size strings strip; do
	rm -f "$TARGET_DIR/usr/bin/$tool"
done
