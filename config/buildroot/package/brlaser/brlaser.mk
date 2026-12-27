################################################################################
#
# brlaser — driver for older Brother laser printers
#
################################################################################

BRLASER_VERSION = 6.2.8
# A branch has the name of the tag, so the address says which one.
BRLASER_SITE = https://github.com/Owl-Maintain/brlaser/archive/refs/tags
BRLASER_SOURCE = v$(BRLASER_VERSION).tar.gz
BRLASER_LICENSE = GPL-2.0+
BRLASER_LICENSE_FILES = COPYING
BRLASER_DEPENDENCIES = cups
# The paths on the target: cups-config names the staging directory.
BRLASER_CONF_OPTS = \
	-DCUPS_CONFIG=$(STAGING_DIR)/usr/bin/cups-config \
	-DCUPS_DATA_DIR=/usr/share/cups \
	-DCUPS_SERVER_BIN=/usr/lib/cups

$(eval $(cmake-package))
