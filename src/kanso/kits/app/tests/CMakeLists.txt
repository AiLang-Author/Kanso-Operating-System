add_executable(app_kit_tests ServerTest.cpp)
target_include_directories(app_kit_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(app_kit_tests PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(app_kit_tests PRIVATE -Wno-multichar)
target_compile_features(app_kit_tests PRIVATE cxx_std_17)
gtest_discover_tests(app_kit_tests DISCOVERY_MODE PRE_TEST)
