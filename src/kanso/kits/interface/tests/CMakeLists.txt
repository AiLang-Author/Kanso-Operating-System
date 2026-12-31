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
