kanso_port_program(Depot)

find_package(CURL REQUIRED)
set(depot_includes
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_SOURCE_DIR}/src/kanso/libs/libkpac/include)
if(TARGET kanso_port_Depot)
	target_include_directories(kanso_port_Depot PRIVATE ${depot_includes})
	target_link_libraries(kanso_port_Depot PUBLIC CURL::libcurl)
endif()
if(TARGET Depot)
	target_include_directories(Depot PRIVATE ${depot_includes})
	target_link_libraries(Depot PRIVATE CURL::libcurl)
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
	target_link_libraries(depot-catalog-test PRIVATE CURL::libcurl)
	set_target_properties(depot-catalog-test PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endif()
