# Added after GTest is defined; the server's own directory comes before it.
add_executable(kanso_bluetooth_audio_tests
	AvdtpTest.cpp
	../Avdtp.cpp
)
target_include_directories(kanso_bluetooth_audio_tests PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/..
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_compile_features(kanso_bluetooth_audio_tests PRIVATE cxx_std_17)
target_link_libraries(kanso_bluetooth_audio_tests PRIVATE GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(kanso_bluetooth_audio_tests)
