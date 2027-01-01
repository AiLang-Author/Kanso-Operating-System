add_executable(locale_kit_tests LocaleKitTest.cpp)
target_include_directories(locale_kit_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(locale_kit_tests PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(locale_kit_tests PRIVATE -Wno-multichar)
target_compile_features(locale_kit_tests PRIVATE cxx_std_17)
gtest_discover_tests(locale_kit_tests DISCOVERY_MODE PRE_TEST)
