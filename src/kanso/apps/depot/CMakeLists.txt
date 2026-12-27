# Ships with the image, and updates itself from the store. libkpac refuses
# to remove it, and only takes a newer, signed version.
kanso_port_program(Depot
	PACKAGE_NET yes
	PACKAGE_SUMMARY "App Store")

find_package(CURL REQUIRED)
# Version compare is pool_evrcmp_str. The image ships libsolv.
find_path(DEPOT_SOLV_INCLUDE NAMES solv/pool.h)
find_library(DEPOT_SOLV_LIBRARY NAMES solv)
if(NOT DEPOT_SOLV_INCLUDE OR NOT DEPOT_SOLV_LIBRARY)
	message(FATAL_ERROR "Depot needs libsolv (pool_evrcmp_str)")
endif()
set(depot_includes
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac/include
	${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac
	${DEPOT_SOLV_INCLUDE})
if(TARGET kanso_port_Depot)
	target_include_directories(kanso_port_Depot PRIVATE ${depot_includes})
	target_link_libraries(kanso_port_Depot PUBLIC CURL::libcurl
		${DEPOT_SOLV_LIBRARY})
endif()
if(TARGET Depot)
	target_include_directories(Depot PRIVATE ${depot_includes})
	target_link_libraries(Depot PRIVATE CURL::libcurl ${DEPOT_SOLV_LIBRARY})
endif()

# libkpac is configured later. The root CMakeLists links it.
if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_executable(depot-catalog-test
		tests/catalog_test.cpp
		Catalog.cpp
		Inspect.cpp
		Helper.cpp
		Http.cpp)
	target_include_directories(depot-catalog-test PRIVATE ${depot_includes})
	target_link_libraries(depot-catalog-test PRIVATE CURL::libcurl
		${DEPOT_SOLV_LIBRARY})
	set_target_properties(depot-catalog-test PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endif()
