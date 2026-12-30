################################################################################
#
# alsa-firmware — firmware for studio and older sound cards
#
################################################################################

ALSA_FIRMWARE_VERSION = 1.2.4
ALSA_FIRMWARE_SOURCE = alsa-firmware-$(ALSA_FIRMWARE_VERSION).tar.bz2
ALSA_FIRMWARE_SITE = https://www.alsa-project.org/files/pub/firmware
ALSA_FIRMWARE_LICENSE = GPL-2.0, redistributable (firmware)
ALSA_FIRMWARE_LICENSE_FILES = \
	COPYING README asihpi/licence.txt ca0132/creative.txt \
	echoaudio/license.txt emu/license.txt hdsploader/README \
	mixartloader/README pcxhrloader/README vxloader/README
# Files both have come from linux-firmware.
ALSA_FIRMWARE_DEPENDENCIES = linux-firmware

# The build runs small programs that write the firmware files, so it uses the
# host's compiler. Nothing compiled is installed. The turtlebeach files are
# links to files their owner has to supply.
define ALSA_FIRMWARE_CONFIGURE_CMDS
	cd $(@D) && $(HOST_CONFIGURE_OPTS) ./configure --prefix=/usr \
		--disable-loader --with-hotplug-dir=/lib/firmware
endef

define ALSA_FIRMWARE_BUILD_CMDS
	$(HOST_MAKE_ENV) $(MAKE) -C $(@D)
endef

define ALSA_FIRMWARE_INSTALL_TARGET_CMDS
	rm -rf $(@D)/out
	$(HOST_MAKE_ENV) $(MAKE) -C $(@D) DESTDIR=$(@D)/out install
	rm -rf $(@D)/out/lib/firmware/turtlebeach
	$(TAR) -C $(@D)/out/lib/firmware -cf - . | \
		$(TAR) -C $(TARGET_DIR)/lib/firmware --skip-old-files -xf -
endef

$(eval $(generic-package))
