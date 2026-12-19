################################################################################
#
# mandoc — real man(1). Buildroot 2024.02 has neither mandoc nor man-db.
#
################################################################################

MANDOC_VERSION = 1.14.6
MANDOC_SOURCE = mandoc-$(MANDOC_VERSION).tar.gz
MANDOC_SITE = https://mandoc.bsd.lv/snapshots
MANDOC_LICENSE = ISC, BSD-2-Clause, BSD-3-Clause
MANDOC_LICENSE_FILES = LICENSE
MANDOC_DEPENDENCIES = less zlib

# configure compiles and runs probes. Pre-answer them for glibc 2.38 so
# the cross compiler never executes a target binary. HAVE_FTS stays off:
# a manual HAVE_FTS forces HAVE_FTS_COMPARE_CONST off, and the bundled
# compat_fts builds without that probe.
define MANDOC_CONFIGURE_CMDS
	printf '%s\n' \
		'PREFIX=/usr' \
		'BINDIR=/usr/bin' \
		'SBINDIR=/usr/sbin' \
		'MANDIR=/usr/share/man' \
		'CC="$(TARGET_CC)"' \
		'CFLAGS="$(TARGET_CFLAGS)"' \
		'LDFLAGS="$(TARGET_LDFLAGS)"' \
		'OSNAME="Kanso"' \
		'UTF8_LOCALE=C.UTF-8' \
		'BINM_PAGER=less' \
		'BUILD_CGI=0' \
		'BUILD_CATMAN=0' \
		'INSTALL_LIBMANDOC=0' \
		'STATIC=""' \
		'HAVE_ATTRIBUTE=1' \
		'HAVE_CMSG=1' \
		'HAVE_DIRENT_NAMLEN=0' \
		'HAVE_EFTYPE=0' \
		'HAVE_ENDIAN=1' \
		'HAVE_ERR=1' \
		'HAVE_FTS=0' \
		'HAVE_GETLINE=1' \
		'HAVE_GETSUBOPT=1' \
		'HAVE_ISBLANK=1' \
		'HAVE_LESS_T=1' \
		'HAVE_MKDTEMP=1' \
		'HAVE_MKSTEMPS=1' \
		'HAVE_NANOSLEEP=1' \
		'HAVE_NTOHL=1' \
		'HAVE_O_DIRECTORY=1' \
		'HAVE_OHASH=0' \
		'HAVE_PATH_MAX=1' \
		'HAVE_PLEDGE=0' \
		'HAVE_PROGNAME=0' \
		'HAVE_REALLOCARRAY=1' \
		'HAVE_RECALLOCARRAY=0' \
		'HAVE_RECVMSG=1' \
		'HAVE_REWB_BSD=0' \
		'HAVE_REWB_SYSV=1' \
		'HAVE_SANDBOX_INIT=0' \
		'HAVE_STRCASESTR=1' \
		'HAVE_STRINGLIST=0' \
		'HAVE_STRLCAT=1' \
		'HAVE_STRLCPY=1' \
		'HAVE_STRNDUP=1' \
		'HAVE_STRPTIME=1' \
		'HAVE_STRSEP=1' \
		'HAVE_STRTONUM=0' \
		'HAVE_SYS_ENDIAN=0' \
		'HAVE_VASPRINTF=1' \
		'HAVE_WCHAR=1' \
		> $(@D)/configure.local
	(cd $(@D) && ./configure)
endef

define MANDOC_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D)
endef

define MANDOC_INSTALL_TARGET_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) DESTDIR=$(TARGET_DIR) install
	printf '%s\n' 'manpath /usr/share/man' > $(TARGET_DIR)/etc/man.conf
endef

$(eval $(generic-package))
