add_executable(kanso_devices_tests
	SysfsDevicesTest.cpp
	../SysfsDevices.cpp
)
target_include_directories(kanso_devices_tests PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/..
)
target_link_libraries(kanso_devices_tests PRIVATE GTest::gtest_main z)
target_compile_features(kanso_devices_tests PRIVATE cxx_std_17)
target_compile_definitions(kanso_devices_tests PRIVATE
	APPS2_SYSFS_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixture")
include(GoogleTest)
gtest_discover_tests(kanso_devices_tests)
