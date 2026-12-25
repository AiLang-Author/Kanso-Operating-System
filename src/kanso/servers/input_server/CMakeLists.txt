file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "/tests/")
list(FILTER SOURCES EXCLUDE REGEX "/main\\.cpp$")

# Restart and Shut down in the team monitor ask AOS Init, as Deskbar does.
list(APPEND SOURCES ${KANSO_SOURCE_DIR}/servers/registrar/InitControl.cpp)

add_library(kanso_input_server STATIC ${SOURCES})
target_include_directories(kanso_input_server PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_CURRENT_SOURCE_DIR}/include
	${KANSO_SOURCE_DIR}/libs/hw
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
	${KANSO_SOURCE_DIR}/servers/registrar
)
kanso_configure_kit(kanso_input_server)
target_link_libraries(kanso_input_server PUBLIC
	kanso_app
	kanso_interface
	kanso_storage
	kanso_shared
	kanso_hw
)

if(KANSO_LINK_PROGRAMS)
	add_executable(kanso_input_server_bin main.cpp)
	set_target_properties(kanso_input_server_bin PROPERTIES OUTPUT_NAME input_server)
	kanso_add_resources(kanso_input_server_bin input_server.rdef)
endif()
