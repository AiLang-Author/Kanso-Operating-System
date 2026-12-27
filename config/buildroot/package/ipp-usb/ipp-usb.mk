################################################################################
#
# ipp-usb — driverless printing over a USB cable
#
################################################################################

IPP_USB_VERSION = 0.9.34
IPP_USB_SITE = $(call github,OpenPrinting,ipp-usb,$(IPP_USB_VERSION))
IPP_USB_LICENSE = BSD-2-Clause
IPP_USB_LICENSE_FILES = LICENSE
IPP_USB_DEPENDENCIES = host-pkgconf libusb
IPP_USB_GOMOD = github.com/OpenPrinting/ipp-usb

# The settings are Kanso's: src/kanso/servers/printers/ipp-usb.conf. The
# quirks are per printer model and come from the project.
define IPP_USB_INSTALL_QUIRKS
	mkdir -p $(TARGET_DIR)/usr/share/ipp-usb/quirks
	$(INSTALL) -m 0644 $(@D)/ipp-usb-quirks/*.conf \
		$(TARGET_DIR)/usr/share/ipp-usb/quirks/
endef
IPP_USB_POST_INSTALL_TARGET_HOOKS += IPP_USB_INSTALL_QUIRKS

$(eval $(golang-package))
