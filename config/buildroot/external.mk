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

# Files for the drivers in linux-drivers.fragment, about 45 MiB. All of it is
# in the linux-firmware tarball. Left out: phone, router and TV parts, and the
# large server network trees (mellanox, netronome, qed, liquidio, prestera).
ifeq ($(BR2_PACKAGE_LINUX_FIRMWARE),y)
# Sound: laptop speaker amplifiers, Creative Core3D, older PCI and USB cards.
LINUX_FIRMWARE_FILES += cs42l43.bin ctefx.bin ctspeq.bin
LINUX_FIRMWARE_DIRS += \
	cirrus emi26 emi62 ess intel/catpt korg ti/tas2563 ti/tas2781 yamaha
# Wi-Fi.
LINUX_FIRMWARE_FILES += \
	agere_ap_fw.bin agere_sta_fw.bin ar5523.bin lbtf_usb.bin rsi_91x.fw \
	sdd_sagrad_1091_1098.bin vntwusb.fw wil6210.brd wil6210.fw wsm_22.bin \
	brcm/bcm43xx*.fw brcm/brcmfmac*.txt \
	mediatek/mt7650*.bin mediatek/mt7662u*.bin mediatek/mt7915*.bin \
	mediatek/mt7916*.bin rtlwifi/rtl8723defw.bin
LINUX_FIRMWARE_DIRS += \
	ath11k/QCN9074 ath12k libertas mwl8k rsi RTL8192E ti-connectivity wfx
# Marvell Wi-Fi and Bluetooth share files. mrvl/prestera is a switch.
LINUX_FIRMWARE_FILES += mrvl/*.bin
# Bluetooth.
LINUX_FIRMWARE_FILES += \
	brcm/BCM-0bb4-0306.hcd mediatek/mt7668pr2h.bin \
	mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin rt3290.bin
LINUX_FIRMWARE_DIRS += ar3k nxp qca
# Wired network cards.
LINUX_FIRMWARE_FILES += \
	myri10ge*.dat rtl_nic/rtl8125b-1.fw rtl_nic/rtl8168g-1.fw
LINUX_FIRMWARE_DIRS += \
	3com acenic adaptec cxgb3 cxgb4 kaweth sun tehuti
# SCSI and Fibre Channel cards, and a card reader.
LINUX_FIRMWARE_FILES += \
	cbfw-*.bin ct2fw-*.bin ctfw-*.bin isci/isci_firmware.bin ql2*_fw.bin
LINUX_FIRMWARE_DIRS += advansys ene-ub6250 qlogic
# USB serial adapters and old webcams.
LINUX_FIRMWARE_FILES += \
	f2255usb.bin mts_*.fw ti_3410.fw ti_5052.fw whiteheat*.fw
LINUX_FIRMWARE_DIRS += edgeport keyspan keyspan_pda moxa vicam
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
