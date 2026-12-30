# Added after GTest is defined. The other side of the link is a plain packet
# reader, so the test does not check openobex against itself.
if(TARGET kanso_bluetooth)
	add_executable(kanso_bluetooth_kit_tests
		ObexTest.cpp
		../ObexLink.cpp
		../ObexPush.cpp
		../ObexReceiver.cpp
		../SdpRecord.cpp
	)
	target_include_directories(kanso_bluetooth_kit_tests PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/..
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_OPENOBEX_INCLUDE_DIR}
	)
	target_compile_features(kanso_bluetooth_kit_tests PRIVATE cxx_std_17)
	target_link_libraries(kanso_bluetooth_kit_tests PRIVATE
		${KANSO_OPENOBEX_LIBRARY} GTest::gtest_main)
	include(GoogleTest)
	gtest_discover_tests(kanso_bluetooth_kit_tests)
endif()
