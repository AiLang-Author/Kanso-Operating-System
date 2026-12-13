# USB kit. Public classes match Haiku. The bus is libusb, not usb_raw.
# The kernel keeps the host controller. Nothing here detaches a kernel driver.
find_path(KANSO_LIBUSB_INCLUDE_DIR NAMES libusb.h PATH_SUFFIXES libusb-1.0)
find_library(KANSO_LIBUSB_LIBRARY NAMES usb-1.0)

if(KANSO_LIBUSB_INCLUDE_DIR AND KANSO_LIBUSB_LIBRARY)
	add_library(kanso_device STATIC linux/USBKit.cpp)
	target_include_directories(kanso_device PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_LIBUSB_INCLUDE_DIR}
	)
	kanso_configure_kit(kanso_device)
	target_link_libraries(kanso_device PUBLIC ${KANSO_LIBUSB_LIBRARY})
else()
	message(STATUS
		"USBKit headers are in place. libusb-1.0 was not found, so kanso_device is not built.")
endif()
