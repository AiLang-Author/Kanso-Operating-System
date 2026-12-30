################################################################################
#
# sevenzip — 7-Zip's command-line program
#
################################################################################

# The version of the App Store's 7zip package.
SEVENZIP_VERSION = 26.06
SEVENZIP_SITE = https://github.com/ip7z/7zip/releases/download/$(SEVENZIP_VERSION)
SEVENZIP_SOURCE = 7z$(subst .,,$(SEVENZIP_VERSION))-src.tar.xz
# The archive has no top folder.
SEVENZIP_STRIP_COMPONENTS = 0
SEVENZIP_LICENSE = LGPL-2.1+ with unRAR restriction, BSD-3-Clause, BSD-2-Clause
SEVENZIP_LICENSE_FILES = DOC/License.txt DOC/copying.txt DOC/unRarLicense.txt
SEVENZIP_CPE_ID_VENDOR = 7-zip
SEVENZIP_CPE_ID_PRODUCT = 7-zip

# USE_ASM is empty: the assembler files need asmc, which nothing here has.
define SEVENZIP_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D)/CPP/7zip/Bundles/Alone2 \
		-f ../../cmpl_gcc_x64.mak CROSS_COMPILE="$(TARGET_CROSS)" USE_ASM=
endef

define SEVENZIP_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/CPP/7zip/Bundles/Alone2/b/g_x64/7zz \
		$(TARGET_DIR)/usr/bin/7zz
	ln -sf 7zz $(TARGET_DIR)/usr/bin/7z
endef

$(eval $(generic-package))
