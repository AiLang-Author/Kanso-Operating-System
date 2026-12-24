################################################################################
#
# kanso-gcc
#
# Buildroot 2024.02 has no BR2_PACKAGE_GCC_TARGET (the gcc package is the
# cross compiler only: gcc-initial and gcc-final). This builds BR2_GCC_VERSION
# (13.2.0), the same version as the cross compiler, so the binaries run on Kanso.
#
# build != host == target. `make all-gcc` cross-compiles the driver and
# cc1. It does not rebuild libgcc or libstdc++; those are already on the
# image from the cross toolchain, and the SDK package copies the start
# files and C++ headers the native driver searches for.
#
################################################################################

KANSO_GCC_VERSION = $(call qstrip,$(BR2_GCC_VERSION))
KANSO_GCC_SITE = $(BR2_GNU_MIRROR:/=)/gcc/gcc-$(KANSO_GCC_VERSION)
KANSO_GCC_SOURCE = gcc-$(KANSO_GCC_VERSION).tar.xz
KANSO_GCC_DL_SUBDIR = gcc
KANSO_GCC_LICENSE = GPL-3.0-with-GCC-exception
KANSO_GCC_LICENSE_FILES = COPYING3
KANSO_GCC_DEPENDENCIES = gmp mpfr mpc zlib host-binutils

# Do not pass --with-as or --with-ld. Those bake the host cross-binutils
# path into the driver. On Kanso, gcc finds /usr/bin/as and /usr/bin/ld.
KANSO_GCC_CONF_OPTS = \
	--prefix=/usr \
	--libdir=/usr/lib \
	--libexecdir=/usr/libexec \
	--build=$(GNU_HOST_NAME) \
	--host=$(GNU_TARGET_NAME) \
	--target=$(GNU_TARGET_NAME) \
	--with-sysroot=/ \
	--with-build-sysroot=$(STAGING_DIR) \
	--with-native-system-header-dir=/usr/include \
	--enable-languages=c,c++ \
	--disable-bootstrap \
	--disable-multilib \
	--disable-libsanitizer \
	--disable-libgomp \
	--disable-libquadmath \
	--disable-libssp \
	--disable-libvtv \
	--disable-libitm \
	--disable-libmpx \
	--disable-nls \
	--disable-lto \
	--disable-plugin \
	--disable-werror \
	--enable-checking=release \
	--enable-shared \
	--enable-static \
	--enable-threads=posix \
	--enable-tls \
	--enable-__cxa_atexit \
	--enable-default-pie \
	--enable-default-ssp \
	--with-arch=x86-64 \
	--with-tune=generic \
	--with-gnu-as \
	--with-gnu-ld \
	--with-gmp=$(STAGING_DIR)/usr \
	--with-mpfr=$(STAGING_DIR)/usr \
	--with-mpc=$(STAGING_DIR)/usr \
	--with-system-zlib \
	--without-isl \
	--without-zstd \
	--with-pkgversion="Kanso GCC $(KANSO_GCC_VERSION)" \
	--with-bugurl="https://github.com/AiLang-Author/Kanso"

define KANSO_GCC_APPLY_UPSTREAM_PATCHES
	$(APPLY_PATCHES) $(@D) $(TOPDIR)/package/gcc/$(KANSO_GCC_VERSION) \*.patch
endef
KANSO_GCC_POST_PATCH_HOOKS += KANSO_GCC_APPLY_UPSTREAM_PATCHES

# Generators (genattrtab and friends) must run on the build machine.
# Target libraries, if configure probes them, use the cross compiler
# that already exists, not the gcc we are in the middle of building.
#
# Do not use TARGET_CONFIGURE_OPTS. It exports DEFAULT_ASSEMBLER and
# DEFAULT_LINKER as the host cross-binutils, and gcc bakes those paths
# into the driver. It also passes _FORTIFY_SOURCE. The toolchain wrapper
# already adds the sysroot; -fno-pie keeps it from forcing PIE on gcc's
# own bootstrap objects (the wrapper honors -fno-pie).
define KANSO_GCC_CONFIGURE_CMDS
	mkdir -p $(@D)/build
	cd $(@D)/build && \
	PATH=$(BR_PATH) \
	CC="$(TARGET_CC)" \
	CXX="$(TARGET_CXX)" \
	AR="$(TARGET_AR)" \
	RANLIB="$(TARGET_RANLIB)" \
	STRIP="$(TARGET_STRIP)" \
	CFLAGS="-O2 -fno-pie -fno-stack-protector" \
	CXXFLAGS="-O2 -fno-pie -fno-stack-protector" \
	LDFLAGS="-fno-pie" \
	CC_FOR_BUILD="$(HOSTCC)" \
	CXX_FOR_BUILD="$(HOSTCXX)" \
	CFLAGS_FOR_BUILD="$(HOST_CFLAGS)" \
	CXXFLAGS_FOR_BUILD="$(HOST_CXXFLAGS)" \
	LDFLAGS_FOR_BUILD="$(HOST_LDFLAGS)" \
	GCC_FOR_TARGET="$(TARGET_CROSS)gcc" \
	CC_FOR_TARGET="$(TARGET_CROSS)gcc" \
	CXX_FOR_TARGET="$(TARGET_CROSS)g++" \
	AR_FOR_TARGET="$(TARGET_CROSS)ar" \
	AS_FOR_TARGET="$(TARGET_CROSS)as" \
	LD_FOR_TARGET="$(TARGET_CROSS)ld" \
	NM_FOR_TARGET="$(TARGET_CROSS)nm" \
	RANLIB_FOR_TARGET="$(TARGET_CROSS)ranlib" \
	CFLAGS_FOR_TARGET="-O2 -march=x86-64 -mtune=generic" \
	CXXFLAGS_FOR_TARGET="-O2 -march=x86-64 -mtune=generic" \
	MAKEINFO=missing \
	../configure \
		$(KANSO_GCC_CONF_OPTS)
endef

define KANSO_GCC_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D)/build \
		gcc_cv_prog_makeinfo_modern=no \
		all-gcc
endef

define KANSO_GCC_INSTALL_TARGET_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D)/build \
		DESTDIR=$(TARGET_DIR) install-gcc
	ln -sf gcc $(TARGET_DIR)/usr/bin/cc
	ln -sf g++ $(TARGET_DIR)/usr/bin/c++
endef

$(eval $(generic-package))
