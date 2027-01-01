file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "/tests/")
add_library(kanso_app STATIC ${SOURCES})
target_include_directories(kanso_app PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
	${KANSO_SOURCE_DIR}/libs/libkanso
)
kanso_configure_kit(kanso_app)
target_compile_options(kanso_app PRIVATE -Waddress-of-packed-member)
target_link_libraries(kanso_app PUBLIC kanso_support kanso_storage)
