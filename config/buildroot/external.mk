include $(sort $(wildcard $(BR2_EXTERNAL_KANSO_PATH)/package/*/*.mk))

# Nouveau's firmware in Linux 6.6 is nvidia/<chip>/*.bin. Buildroot 2024.02
# packages amdgpu, radeon, and i915 from linux-firmware 20240115 and has no
# nouveau option. The nvidia/ directory is in that same tarball (63 MiB).
# linux-firmware.mk is parsed first; its install recipe expands this list.
ifeq ($(BR2_PACKAGE_LINUX_FIRMWARE_AMDGPU),y)
LINUX_FIRMWARE_DIRS += nvidia
endif

# Wi-Fi files the 6.6.18 drivers request that the Buildroot 2024.02 options
# do not list. The iwlwifi options cover one name per older family and the
# Qu / QuZ / cc / so-a0-gf-a0 globs. They miss 100/1000/105/135/2000/2030/
# 5150/6000/6050 and the AX210/AX211/BE200 stepps (gl, ma, so-a0-hr/jf/gf4,
# ty). ath11k has no option; IPQ router SoCs and the phone WCN6750 stay out.
# QCA4019 and WCN3990 stay out for the same reason. WHENCE links (ice.pkg,
# mt7662.bin, rtl8192eefw.bin) are created at install when the target file
# is present, so those names are not repeated here.
ifeq ($(BR2_PACKAGE_LINUX_FIRMWARE_IWLWIFI_22000),y)
LINUX_FIRMWARE_FILES += \
	iwlwifi-100-*.ucode iwlwifi-1000-*.ucode iwlwifi-105-*.ucode \
	iwlwifi-135-*.ucode iwlwifi-2000-*.ucode iwlwifi-2030-*.ucode \
	iwlwifi-5150-*.ucode iwlwifi-6000-*.ucode iwlwifi-6050-*.ucode \
	iwlwifi-gl-*.ucode iwlwifi-gl-*.pnvm \
	iwlwifi-ma-*.ucode iwlwifi-ma-*.pnvm \
	iwlwifi-ty-*.ucode iwlwifi-ty-*.pnvm \
	iwlwifi-so-a0-gf4-* iwlwifi-so-a0-hr-* iwlwifi-so-a0-jf-*
LINUX_FIRMWARE_DIRS += ath11k/QCA6390 ath11k/WCN6855
endif

ifeq ($(BR2_PACKAGE_LINUX_FIRMWARE_ATHEROS_10K_QCA998X),y)
LINUX_FIRMWARE_DIRS += \
	ath10k/QCA9887 ath10k/QCA9888 ath10k/QCA9984 ath10k/QCA99X0
endif

ifeq ($(BR2_PACKAGE_LINUX_FIRMWARE_MEDIATEK_MT7610E),y)
LINUX_FIRMWARE_FILES += \
	mediatek/mt7610u.bin \
	mediatek/mt7615_cr4.bin mediatek/mt7615_n9.bin \
	mediatek/mt7615_rom_patch.bin \
	mediatek/mt7663pr2h.bin mediatek/mt7663_n9_v3.bin \
	mediatek/mt7663pr2h_rebb.bin mediatek/mt7663_n9_rebb.bin
endif

ifeq ($(BR2_PACKAGE_LINUX_FIRMWARE_RTL_88XX),y)
LINUX_FIRMWARE_FILES += \
	rtlwifi/rtl8192fufw.bin rtlwifi/rtl8723befw_36.bin \
	rtlwifi/rtl8812aefw.bin rtlwifi/rtl8812aefw_wowlan.bin \
	rtlwifi/rtl8710bufw_SMIC.bin rtlwifi/rtl8710bufw_UMC.bin \
	rtl_bt/rtl8192ee_fw.bin rtl_bt/rtl8192eu_fw.bin \
	rtl_bt/rtl8821cs_fw.bin rtl_bt/rtl8821cs_config.bin \
	rtl_bt/rtl8852btu_fw.bin rtl_bt/rtl8852btu_config.bin
endif

include $(BR2_EXTERNAL_KANSO_PATH)/board/kanso/pc-x86_64/extra-firmware.mk

# PipeWire's spa ALSA sink is what opens the hardware. The package
# disables it unless udev is on. This image has no udev, no system
# D-Bus, and no systemd. The static context.objects path in
# kanso-pipewire is how the daemon finds the card.
ifeq ($(BR2_PACKAGE_PIPEWIRE),y)
PIPEWIRE_CONF_OPTS := $(filter-out -Dalsa=disabled,$(PIPEWIRE_CONF_OPTS)) -Dalsa=enabled
endif

# RADV, Mesa's AMD Vulkan driver. Buildroot 2024.02 lists broadcom, intel,
# and swrast only. MESA3D_CONF_OPTS expands this list when meson runs, so
# adding to it here reaches the configure line. The swrast option turns on
# Mesa's Vulkan build; radeonsi already pulls in libdrm's amdgpu and LLVM's
# AMDGPU target that RADV needs.
ifeq ($(BR2_PACKAGE_MESA3D_VULKAN_DRIVER)$(BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_RADEONSI),yy)
MESA3D_VULKAN_DRIVERS-y += amd
endif

# hasvk: Mesa's Vulkan driver for Intel Gen7/Gen8 (Ivy Bridge, Haswell,
# Broadwell), the chips crocus drives for OpenGL. ANV starts at Gen9.
ifeq ($(BR2_PACKAGE_MESA3D_VULKAN_DRIVER_INTEL)$(BR2_PACKAGE_MESA3D_GALLIUM_DRIVER_CROCUS),yy)
MESA3D_VULKAN_DRIVERS-y += intel_hasvk
endif
