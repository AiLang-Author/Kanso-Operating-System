file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(FILTER SOURCES EXCLUDE REGEX "/tests/")
add_library(kanso_locale STATIC ${SOURCES})
target_include_directories(kanso_locale PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
)
kanso_configure_kit(kanso_locale)

find_package(PkgConfig REQUIRED)
pkg_check_modules(ICU REQUIRED icu-uc icu-i18n)
if(ICU_INCLUDE_DIRS)
	target_include_directories(kanso_locale PRIVATE ${ICU_INCLUDE_DIRS})
endif()
target_link_libraries(kanso_locale PUBLIC kanso_app ${ICU_LIBRARIES})
