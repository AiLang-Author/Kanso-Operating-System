################################################################################
#
# sof-firmware — Sound Open Firmware for Intel sound DSPs
#
################################################################################

# From the time of Linux 6.6. Later releases add chips 6.6 has no driver for.
SOF_FIRMWARE_VERSION = 2024.03
SOF_FIRMWARE_SITE = https://github.com/thesofproject/sof-bin/releases/download/v$(SOF_FIRMWARE_VERSION)
SOF_FIRMWARE_SOURCE = sof-bin-$(SOF_FIRMWARE_VERSION).tar.gz
SOF_FIRMWARE_LICENSE = BSD-3-Clause and others (firmware)
SOF_FIRMWARE_LICENSE_FILES = LICENCE.Intel Notice.NXP

# sof-ace-tplg is a link to sof-ipc4-tplg. 6.6 looks under the old name.
# The .ldc files only decode the firmware's debug log.
define SOF_FIRMWARE_INSTALL_TARGET_CMDS
	mkdir -p $(TARGET_DIR)/lib/firmware/intel
	for dir in sof sof-tplg sof-ipc4 sof-ipc4-tplg sof-ace-tplg; do \
		rm -rf $(TARGET_DIR)/lib/firmware/intel/$$dir; \
		cp -a $(@D)/$$dir $(TARGET_DIR)/lib/firmware/intel/ || exit 1; \
	done
	find $(TARGET_DIR)/lib/firmware/intel/sof \
		$(TARGET_DIR)/lib/firmware/intel/sof-ipc4 -name '*.ldc' -delete
endef

$(eval $(generic-package))
