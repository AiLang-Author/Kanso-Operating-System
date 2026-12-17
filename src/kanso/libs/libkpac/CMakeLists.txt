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

# Activation writes PostgreSQL. The kpac executable does not link this.
add_library(libkpac_vfs STATIC
	vfs/activate.cpp
)
set_target_properties(libkpac_vfs PROPERTIES OUTPUT_NAME kpac_vfs)
target_include_directories(libkpac_vfs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(libkpac_vfs PUBLIC cxx_std_17)
target_compile_options(libkpac_vfs PRIVATE -Wall -Wextra)
target_link_libraries(libkpac_vfs PUBLIC libkpac pq)

# Stock libsolv. Missing on a host configure is not an error: the direct
# test links a local static library. Do not include solv/repo_haiku.h.
find_path(LIBSOLV_INCLUDE_DIR NAMES solv/pool.h)
find_library(LIBSOLV_LIBRARY NAMES solv)
if(LIBSOLV_INCLUDE_DIR AND LIBSOLV_LIBRARY)
	add_library(libkpac_solv STATIC solv/pool.cpp)
	set_target_properties(libkpac_solv PROPERTIES OUTPUT_NAME kpac_solv)
	target_include_directories(libkpac_solv PUBLIC
		${CMAKE_CURRENT_SOURCE_DIR}/include
		${LIBSOLV_INCLUDE_DIR})
	target_compile_features(libkpac_solv PUBLIC cxx_std_17)
	target_compile_options(libkpac_solv PRIVATE -Wall -Wextra)
	target_link_libraries(libkpac_solv PUBLIC ${LIBSOLV_LIBRARY} z pq)
else()
	message(STATUS "libsolv not found; libkpac_solv is not built")
endif()
