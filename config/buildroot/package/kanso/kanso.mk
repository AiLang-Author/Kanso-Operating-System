################################################################################
#
# kanso
#
################################################################################

# Built from the Kanso checkout this br2-external lives in. Buildroot
# rsyncs it into the build dir; `make kanso-rebuild` picks up edits.
# To build a different checkout (e.g. a lane worktree), put
#   KANSO_OVERRIDE_SRCDIR = /path/to/worktree
# in <O>/local.mk.
KANSO_VERSION = local
KANSO_SITE = $(realpath $(BR2_EXTERNAL_KANSO_PATH)/../..)
KANSO_SITE_METHOD = local
KANSO_LICENSE = MIT
KANSO_INSTALL_STAGING = NO

# The Linux submodule (1.9 GB) and host build dirs are never needed here.
KANSO_OVERRIDE_SRCDIR_RSYNC_EXCLUSIONS = \
	--exclude=/src/linux-upstream \
	--exclude=/build \
	--exclude=/build-* \
	--exclude=/config/buildroot/output

# Buildroot copies the checkout with rsync and no --delete, and CMake builds
# inside that copy. A source file deleted in git, or one that only existed in
# the checkout built before (a lane worktree), stayed in the copy and was
# still globbed into the build. After each copy, list the checkout's source
# files in .kanso-sources; delete the files the previous list had and this
# one does not, and touch the top CMakeLists.txt so CMake globs again.
# Files CMake generates in the copy are never in a list, so they stay.
KANSO_SOURCE_FIND = find src cmake scripts config \
	\( -path src/linux-upstream -o -path config/buildroot/output \) -prune \
	-o -type f \
	\( -name '*.c' -o -name '*.cpp' -o -name '*.cc' -o -name '*.h' \
	-o -name '*.ailang' -o -name '*.rdef' -o -name '*.cmake' \
	-o -name 'CMakeLists.txt' -o -name '*.sh' -o -name '*.patch' \) \
	-print 2>/dev/null | LC_ALL=C sort

define KANSO_DROP_STALE_SOURCES
	cd $(call qstrip,$(SRCDIR)) && $(KANSO_SOURCE_FIND) >$(@D)/.kanso-sources.new
	if [ -f $(@D)/.kanso-sources ]; then \
		cd $(@D) && LC_ALL=C comm -23 .kanso-sources .kanso-sources.new >.kanso-sources.gone; \
		n=$$(wc -l <.kanso-sources.gone); \
		if [ "$$n" -gt 0 ]; then \
			xargs -d '\n' rm -f -- <.kanso-sources.gone; \
			echo "kanso: dropped $$n stale source file(s) from the build copy"; \
			touch CMakeLists.txt; \
		fi; \
	fi
	mv -f $(@D)/.kanso-sources.new $(@D)/.kanso-sources
endef
KANSO_POST_RSYNC_HOOKS += KANSO_DROP_STALE_SOURCES

KANSO_DEPENDENCIES += host-kanso-rc

KANSO_CONF_OPTS = \
	-DCMAKE_BUILD_TYPE=RelWithDebInfo \
	-DFETCHCONTENT_FULLY_DISCONNECTED=ON \
	-DKANSO_RC=$(HOST_DIR)/bin/kanso-rc

ifeq ($(BR2_PACKAGE_KANSO_KITS),y)
KANSO_DEPENDENCIES += icu zlib zstd openssl freetype \
	libpng jpeg-turbo tiff webp libcurl
KANSO_CONF_OPTS += -DKANSO_BUILD_KITS=ON
else
KANSO_CONF_OPTS += -DKANSO_BUILD_KITS=OFF
endif

ifeq ($(BR2_PACKAGE_ALSA_LIB),y)
KANSO_DEPENDENCIES += alsa-lib
endif

ifeq ($(BR2_PACKAGE_PIPEWIRE),y)
KANSO_DEPENDENCIES += pipewire
endif

ifeq ($(BR2_PACKAGE_LIBSOLV),y)
KANSO_DEPENDENCIES += libsolv
endif

# Each library the Kanso CMake finds must be built first. On a clean
# build nothing else orders them (GCC 13 rebuild: Cortex lacked expat).
ifeq ($(BR2_PACKAGE_EXPAT),y)
KANSO_DEPENDENCIES += expat
endif

ifeq ($(BR2_PACKAGE_UTIL_LINUX_LIBBLKID),y)
KANSO_DEPENDENCIES += util-linux
endif

ifeq ($(BR2_PACKAGE_LIBDRM),y)
KANSO_DEPENDENCIES += libdrm
endif

ifeq ($(BR2_PACKAGE_FFMPEG),y)
KANSO_DEPENDENCIES += ffmpeg
endif

# Busybox installs /sbin/poweroff, halt and reboot. Kanso installs after it
# and points them at shutdown, which asks pid 1.
ifeq ($(BR2_PACKAGE_BUSYBOX),y)
KANSO_DEPENDENCIES += busybox
endif

# The OpenGL kit also reads Mesa's extracted source (build/mesa3d-*).
ifeq ($(BR2_PACKAGE_MESA3D),y)
KANSO_DEPENDENCIES += mesa3d
endif

ifeq ($(BR2_PACKAGE_LIBUSB),y)
KANSO_DEPENDENCIES += libusb
endif

ifeq ($(BR2_PACKAGE_SBC),y)
KANSO_DEPENDENCIES += sbc
endif

ifeq ($(BR2_PACKAGE_OPENOBEX),y)
KANSO_DEPENDENCIES += openobex
endif

# The printer service. After cups, whose own cupsd.conf ours replaces.
ifeq ($(BR2_PACKAGE_CUPS),y)
KANSO_DEPENDENCIES += cups
endif

# kpac links zstd and libcrypto, which the kits already require.
# kpac-activate also links libpq.
ifeq ($(BR2_PACKAGE_POSTGRESQL),y)
KANSO_DEPENDENCIES += postgresql
endif

ifeq ($(BR2_PACKAGE_KANSO_TESTS),y)
KANSO_DEPENDENCIES += gtest
KANSO_CONF_OPTS += -DKANSO_BUILD_TESTS=ON
else
KANSO_CONF_OPTS += -DKANSO_BUILD_TESTS=OFF
endif

# PID 1 and the service daemon are AILang. Import.* is cwd-relative, so the
# compiler has to run inside src/kanso/init. Installed as /sbin/init; the
# kernel command line init=/bin/sh is the escape hatch (see run-qemu.sh).
KANSO_AILANG ?= /home/bob/Ailang-Self-Hosting-/ailang.x

define KANSO_BUILD_INIT
	test -x $(KANSO_AILANG)
	cd $(@D)/src/kanso/init && ./ailangc.sh $(KANSO_AILANG) Init.ailang -o $(@D)/kanso-init
	cd $(@D)/src/kanso/init && ./ailangc.sh $(KANSO_AILANG) ServiceDaemonMain.ailang -o $(@D)/kanso-svc
	cd $(@D)/src/kanso/init && ./ailangc.sh $(KANSO_AILANG) BootSplash.ailang -o $(@D)/kanso-bootsplash
	cd $(@D)/src/kanso/init && ./ailangc.sh $(KANSO_AILANG) LoginScreen.ailang -o $(@D)/kanso-login
	cd $(@D)/src/kanso/init && ./ailangc.sh $(KANSO_AILANG) Accounts.ailang -o $(@D)/kanso-accounts
	cd $(@D)/src/kanso/init && ./ailangc.sh $(KANSO_AILANG) KansoSettings.ailang -o $(@D)/kanso-settings
endef
KANSO_POST_BUILD_HOOKS += KANSO_BUILD_INIT

# The web search service (kanso-searxng) reads pages from the internet. It
# runs as an account of its own, which owns only its cache folder.
define KANSO_USERS
	searxng -1 searxng -1 * /var/lib/searxng /bin/false - Web search
endef

# Same guest layout as scripts/kanso-dev.sh. Buildroot builds in $(@D).
define KANSO_INSTALL_TARGET_CMDS
	HOSTCC='$(HOSTCC)' $(@D)/scripts/kanso-stage.sh $(@D) $(TARGET_DIR)$(if $(BR2_PACKAGE_KANSO_TESTS), --tests)
	ln -sfn ../usr/bin/shutdown $(TARGET_DIR)/sbin/poweroff
	ln -sfn ../usr/bin/shutdown $(TARGET_DIR)/sbin/halt
	ln -sfn ../usr/bin/shutdown $(TARGET_DIR)/sbin/reboot
endef

$(eval $(cmake-package))
