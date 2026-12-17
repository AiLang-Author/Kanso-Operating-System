# The image build does not pass this. A missing public key is status 11
# unless a test build sets it, and then only a missing file skips the check.
option(KPAC_TEST_UNSIGNED
	"Skip signature verification when the public key file is missing"
	OFF)

add_executable(kpac-activate main.cpp request.cpp)
target_compile_features(kpac-activate PRIVATE cxx_std_17)
target_compile_options(kpac-activate PRIVATE -Wall -Wextra)
target_include_directories(kpac-activate PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(kpac-activate PRIVATE libkpac libkpac_vfs pq)
if(KPAC_TEST_UNSIGNED)
	target_compile_definitions(kpac-activate PRIVATE KPAC_TEST_UNSIGNED)
endif()

if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_executable(kpac-activate-tests
		kpac_activate_helper_tests.cpp request.cpp)
	target_compile_features(kpac-activate-tests PRIVATE cxx_std_17)
	target_compile_options(kpac-activate-tests PRIVATE -Wall -Wextra)
	target_include_directories(kpac-activate-tests PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR})
	target_link_libraries(kpac-activate-tests PRIVATE libkpac pq crypto)
	if(KPAC_TEST_UNSIGNED)
		target_compile_definitions(kpac-activate-tests PRIVATE
			KPAC_TEST_UNSIGNED)
	endif()
	add_test(NAME kpac_activate_helper COMMAND kpac-activate-tests)
endif()
