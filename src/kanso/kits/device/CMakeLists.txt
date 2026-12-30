# USB Kit (Haiku's BUSBRoster, BUSBDevice and friends) on the Linux USB
# interfaces: usbfs, sysfs and kernel uevents. No library underneath; the
# kernel keeps the host controller.
add_library(kanso_device STATIC
	linux/USBKit.cpp
	linux/Usbfs.cpp)
target_include_directories(kanso_device PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}/linux
)
kanso_configure_kit(kanso_device)
