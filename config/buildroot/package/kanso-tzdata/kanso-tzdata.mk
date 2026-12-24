################################################################################
#
# kanso-tzdata
#
# Buildroot 2024.02 ships tzdata 2023c. This package tracks the current IANA
# release: bump KANSO_TZDATA_VERSION and the hashes, nothing else. zic comes
# from the tzcode of the same release, so data and compiler always match.
# One slim copy of each zone; no posix/ or right/ trees.
#
################################################################################

KANSO_TZDATA_VERSION = 2026f
KANSO_TZDATA_SOURCE = tzdata$(KANSO_TZDATA_VERSION).tar.gz
KANSO_TZDATA_SITE = https://data.iana.org/time-zones/releases
KANSO_TZDATA_EXTRA_DOWNLOADS = tzcode$(KANSO_TZDATA_VERSION).tar.gz
KANSO_TZDATA_STRIP_COMPONENTS = 0
KANSO_TZDATA_LICENSE = Public domain
KANSO_TZDATA_LICENSE_FILES = LICENSE

# Order matters: backward links into zones the others define.
KANSO_TZDATA_ZONELIST = \
	africa antarctica asia australasia europe northamerica \
	southamerica etcetera backward factory

KANSO_TZDATA_LOCALTIME = $(call qstrip,$(BR2_PACKAGE_KANSO_TZDATA_LOCALTIME))

# The code goes beside the data, the tzdb layout its Makefile expects.
define KANSO_TZDATA_EXTRACT_CODE
	tar -xzf $(KANSO_TZDATA_DL_DIR)/tzcode$(KANSO_TZDATA_VERSION).tar.gz \
		-C $(@D)
endef
KANSO_TZDATA_POST_EXTRACT_HOOKS += KANSO_TZDATA_EXTRACT_CODE

define KANSO_TZDATA_BUILD_CMDS
	$(MAKE) -C $(@D) CC="$(HOSTCC)" CFLAGS="$(HOST_CFLAGS)" \
		LDFLAGS="$(HOST_LDFLAGS)" zic
	rm -rf $(@D)/_output
	cd $(@D) && for zone in $(KANSO_TZDATA_ZONELIST); do \
		./zic -d _output $$zone || exit 1; \
	done
endef

define KANSO_TZDATA_INSTALL_TARGET_CMDS
	rm -rf $(TARGET_DIR)/usr/share/zoneinfo
	$(INSTALL) -d -m 0755 $(TARGET_DIR)/usr/share/zoneinfo
	cp -a $(@D)/_output/. $(TARGET_DIR)/usr/share/zoneinfo/
	$(INSTALL) -m 0644 $(@D)/zone.tab $(@D)/zone1970.tab $(@D)/iso3166.tab \
		$(TARGET_DIR)/usr/share/zoneinfo/
	echo "$(KANSO_TZDATA_VERSION)" >$(TARGET_DIR)/usr/share/zoneinfo/+VERSION
	test -f $(TARGET_DIR)/usr/share/zoneinfo/$(KANSO_TZDATA_LOCALTIME)
	ln -sfn ../usr/share/zoneinfo/$(KANSO_TZDATA_LOCALTIME) \
		$(TARGET_DIR)/etc/localtime
	echo "$(KANSO_TZDATA_LOCALTIME)" >$(TARGET_DIR)/etc/timezone
endef

$(eval $(generic-package))
