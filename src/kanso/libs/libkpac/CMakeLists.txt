add_library(libkpac STATIC
	kpac_util.cpp
	kpac_create.cpp
	kpac_read.cpp
	kpac_rsrc.cpp
	kpac_sign.cpp
)
# Depot.so links this archive. A shared module needs position-independent objects.
set_target_properties(libkpac PROPERTIES
	OUTPUT_NAME kpac
	POSITION_INDEPENDENT_CODE ON)
target_include_directories(libkpac PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(libkpac PUBLIC cxx_std_17)
target_compile_options(libkpac PRIVATE -Wall -Wextra)
target_link_libraries(libkpac PUBLIC zstd crypto)

if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_executable(kpac-format-tests tests/kpac_tests.cpp)
	target_link_libraries(kpac-format-tests PRIVATE libkpac)
	add_test(NAME kpac_format COMMAND kpac-format-tests)
	add_executable(kpac-fetch-tests tests/kpac_fetch_tests.cpp)
	target_include_directories(kpac-fetch-tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
	target_link_libraries(kpac-fetch-tests PRIVATE libkpac)
	add_test(NAME kpac_fetch COMMAND kpac-fetch-tests)
endif()

# Activation writes PostgreSQL. The kpac executable does not link this.
add_library(libkpac_vfs STATIC
	vfs/activate.cpp
	vfs/cli_launch.cpp
	vfs/system_update.cpp
)
set_target_properties(libkpac_vfs PROPERTIES OUTPUT_NAME kpac_vfs)
target_include_directories(libkpac_vfs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(libkpac_vfs PUBLIC cxx_std_17)
target_compile_options(libkpac_vfs PRIVATE -Wall -Wextra)
target_link_libraries(libkpac_vfs PUBLIC libkpac pq)

# Stock libsolv. The image builds it; a host configure also accepts the
# Buildroot sysroot. Missing is not an error. Do not include solv/repo_haiku.h.
set(_kpac_solv_roots)
if(DEFINED ENV{KANSO_BR})
	list(APPEND _kpac_solv_roots "$ENV{KANSO_BR}")
endif()
if(DEFINED ENV{HOME})
	list(APPEND _kpac_solv_roots "$ENV{HOME}/kanso-br")
endif()
set(_kpac_solv_inc_hints)
set(_kpac_solv_lib_hints)
foreach(_root ${_kpac_solv_roots})
	list(APPEND _kpac_solv_inc_hints
		"${_root}/host/x86_64-buildroot-linux-gnu/sysroot/usr/include")
	list(APPEND _kpac_solv_lib_hints
		"${_root}/host/x86_64-buildroot-linux-gnu/sysroot/usr/lib")
endforeach()
find_path(LIBSOLV_INCLUDE_DIR NAMES solv/pool.h HINTS ${_kpac_solv_inc_hints})
find_library(LIBSOLV_LIBRARY NAMES solv HINTS ${_kpac_solv_lib_hints})
# libpq-dev's libpq.so may be absent. The runtime soname still links.
find_library(LIBPQ_LIBRARY NAMES pq)
if(NOT LIBPQ_LIBRARY)
	file(GLOB LIBPQ_LIBRARY LIST_DIRECTORIES false
		/usr/lib/*/libpq.so.5 /usr/lib/libpq.so.5)
	if(LIBPQ_LIBRARY)
		list(GET LIBPQ_LIBRARY 0 LIBPQ_LIBRARY)
	else()
		set(LIBPQ_LIBRARY pq)
	endif()
endif()
if(LIBSOLV_INCLUDE_DIR AND LIBSOLV_LIBRARY)
	add_library(libkpac_solv STATIC solv/pool.cpp solv/plan.cpp solv/install.cpp)
	# Depot.so links this archive too.
	set_target_properties(libkpac_solv PROPERTIES
		OUTPUT_NAME kpac_solv
		POSITION_INDEPENDENT_CODE ON)
	target_include_directories(libkpac_solv PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/include
		${LIBSOLV_INCLUDE_DIR})
	target_compile_features(libkpac_solv PUBLIC cxx_std_17)
	target_compile_options(libkpac_solv PRIVATE -Wall -Wextra)
	target_link_libraries(libkpac_solv PUBLIC ${LIBSOLV_LIBRARY} z ${LIBPQ_LIBRARY})
	if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
		add_executable(kpac-solv-tests solv/kpac_solv_tests.cpp)
		target_link_libraries(kpac-solv-tests PRIVATE libkpac_solv)
		add_test(NAME kpac_solv COMMAND kpac-solv-tests)
		add_executable(kpac-install-tests solv/kpac_install_tests.cpp)
		target_link_libraries(kpac-install-tests PRIVATE libkpac_solv)
		add_test(NAME kpac_install COMMAND kpac-install-tests)
	endif()
else()
	message(STATUS "libsolv not found; libkpac_solv is not built")
endif()
