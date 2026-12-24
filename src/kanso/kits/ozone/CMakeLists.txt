# Chromium, Chrome, and Electron link this static library with libbe.
# The library itself does not link libbe: a unit test can compile the
# blit and the window policy without app_server.
add_library(kanso_ozone STATIC
	kanso_ozone.cpp
	sse2_blit.cpp
	window_policy.cpp
	cursor_map.cpp
	frame_metrics.cpp
	work_area.cpp
)
target_include_directories(kanso_ozone PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}
)
target_include_directories(kanso_ozone PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
kanso_configure_kit(kanso_ozone)

# x86-64 baseline is SSE2, the same floor as Iceweasel's -march=x86-64.
# The -mno-* flags stop a later GCC from emitting SSE3 or AVX.
set(_kanso_ozone_isa
	-march=x86-64
	-mtune=generic
	-mno-sse3
	-mno-ssse3
	-mno-sse4.1
	-mno-sse4.2
	-mno-avx
	-mno-avx2
	-mno-avx512f
)
include(CheckCXXCompilerFlag)
check_cxx_compiler_flag("-mno-avx512f" KANSO_OZONE_NO_AVX512F)
if(NOT KANSO_OZONE_NO_AVX512F)
	list(REMOVE_ITEM _kanso_ozone_isa -mno-avx512f)
endif()
target_compile_options(kanso_ozone PRIVATE ${_kanso_ozone_isa})
