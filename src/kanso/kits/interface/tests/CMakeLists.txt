# Not registered with ctest: it needs app_server, so run it in a guest.
add_executable(window_stack_test WindowStackTest.cpp)
target_include_directories(window_stack_test PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/include/flat/interface
)
target_link_libraries(window_stack_test PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(window_stack_test PRIVATE -Wno-multichar)
target_compile_features(window_stack_test PRIVATE cxx_std_17)

add_executable(interface_value_tests InterfaceValueTest.cpp)
target_include_directories(interface_value_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(interface_value_tests PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(interface_value_tests PRIVATE -Wno-multichar)
target_compile_features(interface_value_tests PRIVATE cxx_std_17)
gtest_discover_tests(interface_value_tests DISCOVERY_MODE PRE_TEST)

# Not registered with ctest: it needs app_server, so run it in a guest.
add_executable(interface_guest_tests InterfaceGuestTest.cpp)
target_include_directories(interface_guest_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/include/flat/interface
)
target_link_libraries(interface_guest_tests PRIVATE
	kanso_be kanso GTest::gtest_main)
target_compile_options(interface_guest_tests PRIVATE -Wno-multichar)
target_compile_features(interface_guest_tests PRIVATE cxx_std_17)
