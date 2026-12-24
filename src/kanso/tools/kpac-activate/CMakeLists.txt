# The image build does not pass this. A missing public key is status 11
# unless a test build sets it, and then only a missing file skips the check.
option(KPAC_TEST_UNSIGNED
	"Skip signature verification when the public key file is missing"
	OFF)

# The host compiler has no libpq-dev. The Buildroot sysroot header is the
# one the solver already uses. A cross build has the header in its sysroot.
# The linker still asks for -lpq, and only libpq.so.5 is installed.
if(NOT CMAKE_CROSSCOMPILING AND LIBSOLV_INCLUDE_DIR)
	target_include_directories(libkpac_vfs PRIVATE ${LIBSOLV_INCLUDE_DIR})
endif()
set(_kpac_host_pq /usr/lib/x86_64-linux-gnu/libpq.so.5)
if(NOT CMAKE_CROSSCOMPILING AND EXISTS "${_kpac_host_pq}")
	set(_kpac_pq_dir ${CMAKE_CURRENT_BINARY_DIR}/host-pq)
	file(MAKE_DIRECTORY ${_kpac_pq_dir})
	file(CREATE_LINK ${_kpac_host_pq} ${_kpac_pq_dir}/libpq.so SYMBOLIC)
endif()

find_package(CURL REQUIRED)
add_executable(kpac-activate main.cpp request.cpp apply.cpp kpac_fetch.cpp)
target_compile_features(kpac-activate PRIVATE cxx_std_17)
target_compile_options(kpac-activate PRIVATE -Wall -Wextra)
target_include_directories(kpac-activate PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac)
target_link_libraries(kpac-activate PRIVATE libkpac libkpac_vfs pq CURL::libcurl)
if(_kpac_pq_dir)
	target_link_directories(kpac-activate BEFORE PRIVATE ${_kpac_pq_dir})
	target_link_options(kpac-activate PRIVATE
		"-Wl,-rpath-link,/usr/lib/x86_64-linux-gnu")
endif()
if(TARGET libkpac_solv)
	target_link_libraries(kpac-activate PRIVATE libkpac_solv)
endif()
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
	if(LIBSOLV_INCLUDE_DIR)
		target_include_directories(kpac-activate-tests PRIVATE
			${LIBSOLV_INCLUDE_DIR})
	endif()
	target_link_libraries(kpac-activate-tests PRIVATE libkpac pq crypto)
	if(_kpac_pq_dir)
		target_link_directories(kpac-activate-tests BEFORE PRIVATE ${_kpac_pq_dir})
		target_link_options(kpac-activate-tests PRIVATE
			"-Wl,-rpath-link,/usr/lib/x86_64-linux-gnu")
	endif()
	if(KPAC_TEST_UNSIGNED)
		target_compile_definitions(kpac-activate-tests PRIVATE
			KPAC_TEST_UNSIGNED)
	endif()
	add_test(NAME kpac_activate_helper COMMAND kpac-activate-tests)

	add_executable(kpac-vfs-activate-tests
		../../libs/libkpac/tests/kpac_activate_tests.cpp)
	target_compile_features(kpac-vfs-activate-tests PRIVATE cxx_std_17)
	target_compile_options(kpac-vfs-activate-tests PRIVATE -Wall -Wextra)
	target_include_directories(kpac-vfs-activate-tests PRIVATE
		${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac)
	if(LIBSOLV_INCLUDE_DIR)
		target_include_directories(kpac-vfs-activate-tests PRIVATE
			${LIBSOLV_INCLUDE_DIR})
	endif()
	target_link_libraries(kpac-vfs-activate-tests PRIVATE
		libkpac libkpac_vfs pq crypto)
	if(_kpac_pq_dir)
		target_link_directories(kpac-vfs-activate-tests BEFORE PRIVATE
			${_kpac_pq_dir})
		target_link_options(kpac-vfs-activate-tests PRIVATE
			"-Wl,-rpath-link,/usr/lib/x86_64-linux-gnu")
	endif()
	add_test(NAME kpac_vfs_activate COMMAND kpac-vfs-activate-tests)

	add_executable(kpac-fetch-fill-tests
		../../libs/libkpac/tests/kpac_fetch_fill_tests.cpp
		kpac_fetch.cpp)
	target_compile_features(kpac-fetch-fill-tests PRIVATE cxx_std_17)
	target_compile_options(kpac-fetch-fill-tests PRIVATE -Wall -Wextra)
	target_include_directories(kpac-fetch-fill-tests PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac
		${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac/include)
	target_link_libraries(kpac-fetch-fill-tests PRIVATE libkpac CURL::libcurl)
	add_test(NAME kpac_fetch_fill COMMAND kpac-fetch-fill-tests)

	if(TARGET libkpac_solv)
		add_executable(kpac-apply-tests
			kpac_apply_tests.cpp request.cpp apply.cpp kpac_fetch.cpp)
		target_compile_features(kpac-apply-tests PRIVATE cxx_std_17)
		target_compile_options(kpac-apply-tests PRIVATE -Wall -Wextra)
		target_include_directories(kpac-apply-tests PRIVATE
			${CMAKE_CURRENT_SOURCE_DIR}
			${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac)
		target_compile_definitions(kpac-apply-tests PRIVATE
			KPAC_TEST_UNSIGNED)
		target_link_libraries(kpac-apply-tests PRIVATE
			libkpac libkpac_vfs libkpac_solv pq crypto CURL::libcurl)
		if(_kpac_pq_dir)
			target_link_directories(kpac-apply-tests BEFORE PRIVATE
				${_kpac_pq_dir})
			target_link_options(kpac-apply-tests PRIVATE
				"-Wl,-rpath-link,/usr/lib/x86_64-linux-gnu")
		endif()
		add_test(NAME kpac_apply COMMAND kpac-apply-tests)
	endif()
endif()
