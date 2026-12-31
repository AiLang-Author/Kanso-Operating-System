# Links the shared libraries. The tests in the parent folder link the static
# ones and are not part of a cross build.
add_executable(resource_strings_tests ResourceStringsTest.cpp)
target_include_directories(resource_strings_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(resource_strings_tests PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(resource_strings_tests PRIVATE -Wno-multichar)
target_compile_features(resource_strings_tests PRIVATE cxx_std_17)
gtest_discover_tests(resource_strings_tests DISCOVERY_MODE PRE_TEST)

add_executable(disk_roster_tests DiskRosterTest.cpp)
target_include_directories(disk_roster_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(disk_roster_tests PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(disk_roster_tests PRIVATE -Wno-multichar)
target_compile_features(disk_roster_tests PRIVATE cxx_std_17)
gtest_discover_tests(disk_roster_tests DISCOVERY_MODE PRE_TEST)
