add_library(kanso_bluetooth_server STATIC
	AudioHost.cpp
	BluetoothServerApp.cpp
	BondStore.cpp
	DeviceNames.cpp
	HidHost.cpp
	MgmtLink.cpp
	PanLink.cpp
	Sdp.cpp
	SdpServer.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/BluetoothSocket.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/SdpRecord.cpp
	${KANSO_SOURCE_DIR}/kits/media/ServiceFd.cpp
	${KANSO_SOURCE_DIR}/tools/SystemSettings.cpp
)
target_include_directories(kanso_bluetooth_server PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_CURRENT_SOURCE_DIR}/../bluetooth_audio
	${KANSO_SOURCE_DIR}/kits/media
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/include
	${KANSO_SOURCE_DIR}/kits/bluetooth
)
kanso_configure_kit(kanso_bluetooth_server)

if(KANSO_LINK_PROGRAMS)
	add_executable(bluetooth_server main.cpp)
	target_include_directories(bluetooth_server PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat
	)
	kanso_add_resources(bluetooth_server bluetooth_server.rdef)

	add_executable(bluetooth_check bluetooth_check.cpp)
	target_include_directories(bluetooth_check PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/kits/bluetooth
	)
endif()
