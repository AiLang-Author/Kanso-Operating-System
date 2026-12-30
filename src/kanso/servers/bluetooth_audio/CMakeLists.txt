# Plays sound on Bluetooth speakers and headsets. The code in pipewire/ is
# PipeWire 0.3.81's own Bluetooth sink (MIT), cut down to what works without
# BlueZ and D-Bus. libsbc (LGPL, shared) is the encoder every device takes.
# Linked in KansoShared.cmake.
if(NOT KANSO_LINK_PROGRAMS)
	return()
endif()
find_path(KANSO_SBC_INCLUDE_DIR NAMES sbc/sbc.h)
find_library(KANSO_SBC_LIBRARY NAMES sbc)
include(${CMAKE_SOURCE_DIR}/cmake/KansoPipeWire.cmake)
if(NOT KANSO_SBC_INCLUDE_DIR OR NOT KANSO_SBC_LIBRARY
		OR NOT KANSO_AUDIO_PW_FOUND)
	message(STATUS "libsbc or PipeWire was not found, so Bluetooth sound is not built.")
	return()
endif()

add_library(kanso_bluetooth_sink STATIC
	pipewire/a2dp-codec-sbc.c
	pipewire/media-codecs.c
	pipewire/media-sink.c
	pipewire/transport.c
)
target_compile_definitions(kanso_bluetooth_sink PRIVATE _GNU_SOURCE)
target_compile_options(kanso_bluetooth_sink PRIVATE -Wall)
target_include_directories(kanso_bluetooth_sink PRIVATE
	${KANSO_SBC_INCLUDE_DIR}
	${KANSO_AUDIO_PW_INCLUDE_DIRS}
)

add_executable(bluetooth_audio
	main.cpp
	Avdtp.cpp
	Speaker.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/BluetoothSocket.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/SdpRecord.cpp
	${KANSO_SOURCE_DIR}/kits/media/AudioRoute.cpp
	${KANSO_SOURCE_DIR}/kits/media/ServiceFd.cpp
)
target_compile_features(bluetooth_audio PRIVATE cxx_std_17)
target_compile_options(bluetooth_audio PRIVATE -Wall -Wno-multichar)
target_include_directories(bluetooth_audio PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/kits/bluetooth
	${KANSO_SOURCE_DIR}/kits/media
	${KANSO_SOURCE_DIR}/libs/include
	${KANSO_AUDIO_PW_INCLUDE_DIRS}
)
# ServiceFd.cpp takes glibc's headers, the rest Kanso's.
set_source_files_properties(main.cpp Avdtp.cpp Speaker.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/BluetoothSocket.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/SdpRecord.cpp
	PROPERTIES INCLUDE_DIRECTORIES "${KANSO_SOURCE_DIR}/libs/include/flat")
