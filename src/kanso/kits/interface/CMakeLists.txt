file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "/tests/")
add_library(kanso_interface STATIC ${SOURCES})
target_include_directories(kanso_interface PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
	${HAIKU_SOURCE_DIR}/src/kits/interface/layouter
	${HAIKU_SOURCE_DIR}/src/kits/interface/textview_support
)
kanso_configure_kit(kanso_interface)
target_link_libraries(kanso_interface PUBLIC kanso_app)
