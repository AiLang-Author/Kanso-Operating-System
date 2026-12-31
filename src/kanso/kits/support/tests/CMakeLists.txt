add_executable(support_kit_tests CompressionStreamTest.cpp JobTest.cpp)
target_include_directories(support_kit_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(support_kit_tests PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(support_kit_tests PRIVATE -Wno-multichar)
target_compile_features(support_kit_tests PRIVATE cxx_std_17)
gtest_discover_tests(support_kit_tests DISCOVERY_MODE PRE_TEST)
