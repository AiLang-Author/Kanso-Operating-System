################################################################################
#
# atmel-firmware — firmware for Atmel AT76C50x Wi-Fi
#
################################################################################

ATMEL_FIRMWARE_VERSION = 1.3
ATMEL_FIRMWARE_SITE = http://www.thekelleys.org.uk/atmel
ATMEL_FIRMWARE_LICENSE = Atmel firmware licence (redistributable)
ATMEL_FIRMWARE_LICENSE_FILES = COPYING

define ATMEL_FIRMWARE_INSTALL_TARGET_CMDS
	mkdir -p $(TARGET_DIR)/lib/firmware
	$(INSTALL) -m 0644 $(@D)/images/*.bin $(@D)/images.usb/*.bin \
		$(TARGET_DIR)/lib/firmware/
endef

$(eval $(generic-package))
