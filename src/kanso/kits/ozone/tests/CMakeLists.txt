# Blit, policy, cursors, frame metrics, and work area. No app_server and no libbe.
set(_kanso_ozone_isa
	-march=x86-64
	-mtune=generic
	-mno-sse3
	-mno-ssse3
	-mno-sse4.1
	-mno-sse4.2
	-mno-avx
	-mno-avx2
)
if(KANSO_OZONE_NO_AVX512F)
	list(APPEND _kanso_ozone_isa -mno-avx512f)
endif()

add_executable(kanso_ozone_unit
	ozone_test.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/../sse2_blit.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/../window_policy.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/../cursor_map.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/../frame_metrics.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/../work_area.cpp
)
target_include_directories(kanso_ozone_unit PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}/..
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_compile_features(kanso_ozone_unit PRIVATE cxx_std_17)
target_compile_options(kanso_ozone_unit PRIVATE
	-Wno-multichar
	${_kanso_ozone_isa}
)
add_test(NAME kanso_ozone_unit COMMAND kanso_ozone_unit)

add_test(NAME kanso_ozone_isa
	COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/check_isa.sh
		${CMAKE_BINARY_DIR}/src/kanso/kits/ozone/CMakeFiles/kanso_ozone.dir
)
