# The one Settings window. Its pages use the parts of the older panels that
# do the work, so there is one copy of each.
if(NOT TARGET kanso_print)
	message(STATUS "Settings needs the Print Kit; not built.")
	return()
endif()

kanso_port_program(Settings
	LIBS kanso_bnetapi kanso_print kanso_media_so kanso_notification
		kanso_translation_so kanso_tracker_so z
	RDEFS Settings.rdef
)

# System Update gets the system package the way the App Store gets an app.
find_package(CURL REQUIRED)
find_path(DEPOT_SOLV_INCLUDE NAMES solv/pool.h)
find_library(DEPOT_SOLV_LIBRARY NAMES solv)

foreach(_target kanso_port_Settings Settings)
	if(TARGET ${_target})
		target_link_libraries(${_target} PRIVATE CURL::libcurl
			${DEPOT_SOLV_LIBRARY})
		target_include_directories(${_target} PRIVATE
			${KANSO_SOURCE_DIR}/apps/depot
			${KANSO_SOURCE_DIR}/apps/devices
			${KANSO_SOURCE_DIR}/apps/kansotask
			${KANSO_SOURCE_DIR}/apps/networkstatus
			${KANSO_SOURCE_DIR}/bin/desklink
			${KANSO_SOURCE_DIR}/kits/bluetooth
			${KANSO_SOURCE_DIR}/kits/network/libnetapi
			${KANSO_SOURCE_DIR}/kits/print
			${KANSO_SOURCE_DIR}/libs/libkpac
			${KANSO_SOURCE_DIR}/libs/libkpac/include
			${DEPOT_SOLV_INCLUDE}
			${KANSO_SOURCE_DIR}/preferences/input
			${KANSO_SOURCE_DIR}/preferences/keymap
			${KANSO_SOURCE_DIR}/preferences/media
			${KANSO_SOURCE_DIR}/preferences/screen
			${KANSO_SOURCE_DIR}/servers/app_server
			${KANSO_SOURCE_DIR}/preferences/time
			${KANSO_SOURCE_DIR}/preferences/users
			${KANSO_SOURCE_DIR}/servers/input_server/include
			${HAIKU_SOURCE_DIR}/headers/private/input
			${HAIKU_SOURCE_DIR}/headers/os/add-ons/input_server)
		target_sources(${_target} PRIVATE
			${KANSO_SOURCE_DIR}/apps/depot/Catalog.cpp
			${KANSO_SOURCE_DIR}/apps/depot/Helper.cpp
			${KANSO_SOURCE_DIR}/apps/depot/Http.cpp
			${KANSO_SOURCE_DIR}/apps/depot/Inspect.cpp
			${KANSO_SOURCE_DIR}/apps/devices/Device.cpp
			${KANSO_SOURCE_DIR}/apps/devices/DevicesView.cpp
			${KANSO_SOURCE_DIR}/apps/devices/PropertyList.cpp
			${KANSO_SOURCE_DIR}/apps/devices/SysfsDevices.cpp
			${KANSO_SOURCE_DIR}/apps/kansotask/PowerProfiles.cpp
			${KANSO_SOURCE_DIR}/apps/networkstatus/WifiJoin.cpp
			${KANSO_SOURCE_DIR}/bin/desklink/MixerControl.cpp
			${KANSO_SOURCE_DIR}/preferences/input/InputTouchpadPref.cpp
			${KANSO_SOURCE_DIR}/preferences/keymap/Keymap.cpp
			${KANSO_SOURCE_DIR}/preferences/media/PwDeviceList.cpp
			${KANSO_SOURCE_DIR}/preferences/screen/LayoutView.cpp
			${KANSO_SOURCE_DIR}/preferences/screen/MonitorLayout.cpp
			${KANSO_SOURCE_DIR}/preferences/time/ClockGate.cpp
			${KANSO_SOURCE_DIR}/preferences/users/AccountDialogs.cpp
			${KANSO_SOURCE_DIR}/preferences/users/Accounts.cpp)
	endif()
endforeach()
unset(_target)
