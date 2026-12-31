add_executable(media_ring_tests
	SoundGetDataAtTest.cpp
	SoundTestStubs.cpp
	../Sound.cpp
	ConnectionRingTest.cpp
	MixPeriodTest.cpp
	DeviceClockTest.cpp
	AudioRouteTest.cpp
	VideoPresentTest.cpp
	../ConnectionRing.cpp
	../MixPeriod.cpp
	../WavPcm.cpp
	../DeviceClock.cpp
	../AudioRoute.cpp
	../VideoPresent.cpp
)
target_include_directories(media_ring_tests PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/..
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/libkanso
)
target_link_libraries(media_ring_tests PRIVATE kanso kanso_be GTest::gtest_main)
target_compile_options(media_ring_tests PRIVATE -Wno-multichar)
set_target_properties(media_ring_tests PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
)
if(TARGET media_codec)
	target_sources(media_ring_tests PRIVATE CodecWorkerTest.cpp)
	target_compile_definitions(media_ring_tests PRIVATE
		"MEDIA_CODEC_PATH=\"$<TARGET_FILE:media_codec>\"")
	add_dependencies(media_ring_tests media_codec)
endif()
gtest_discover_tests(media_ring_tests DISCOVERY_MODE PRE_TEST)
