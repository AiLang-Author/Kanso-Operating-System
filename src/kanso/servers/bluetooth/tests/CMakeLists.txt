# Added after GTest is defined; the server's own directory comes before it.
add_executable(kanso_bluetooth_tests
	BluetoothTest.cpp
	../BondStore.cpp
	../DeviceNames.cpp
	../HidHost.cpp
	../PanLink.cpp
	../Sdp.cpp
	../SdpServer.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/BluetoothSocket.cpp
	${KANSO_SOURCE_DIR}/kits/bluetooth/SdpRecord.cpp
	${KANSO_SOURCE_DIR}/tools/SystemSettings.cpp
)
target_include_directories(kanso_bluetooth_tests PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/..
	${KANSO_SOURCE_DIR}/kits/bluetooth
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/include
)
target_compile_features(kanso_bluetooth_tests PRIVATE cxx_std_17)
target_link_libraries(kanso_bluetooth_tests PRIVATE GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(kanso_bluetooth_tests)
