# Bluetooth Kit: Haiku's class names over bluetooth_server. File transfer is
# openobex (LGPL, linked as a shared library).
find_path(KANSO_OPENOBEX_INCLUDE_DIR NAMES openobex/obex.h)
find_library(KANSO_OPENOBEX_LIBRARY NAMES openobex)
if(KANSO_OPENOBEX_INCLUDE_DIR AND KANSO_OPENOBEX_LIBRARY)
	add_library(kanso_bluetooth STATIC
		BluetoothSocket.cpp
		DeviceClass.cpp
		DiscoveryAgent.cpp
		FileSender.cpp
		LocalDevice.cpp
		ObexLink.cpp
		ObexPush.cpp
		ObexReceiver.cpp
		RemoteDevice.cpp
		SdpRecord.cpp
	)
	target_include_directories(kanso_bluetooth PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat
	)
	target_include_directories(kanso_bluetooth PRIVATE
		${KANSO_OPENOBEX_INCLUDE_DIR})
	kanso_configure_kit(kanso_bluetooth)
else()
	message(STATUS "openobex was not found, so the Bluetooth Kit is not built.")
endif()
