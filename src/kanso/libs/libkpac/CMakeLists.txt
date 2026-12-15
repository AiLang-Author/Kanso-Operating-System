add_library(libkpac STATIC
	kpac_util.cpp
	kpac_create.cpp
	kpac_read.cpp
	kpac_rsrc.cpp
)
set_target_properties(libkpac PROPERTIES OUTPUT_NAME kpac)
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
