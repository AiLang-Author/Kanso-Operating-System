# FileManager application. The archive must not define main: the link probe
# whole-archives every .a. KANSO_STATIC_ARCHIVE empties main() in this TU.
add_library(kanso_FileManager STATIC main.cpp)
target_include_directories(kanso_FileManager PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/tracker
)
target_compile_definitions(kanso_FileManager PRIVATE KANSO_STATIC_ARCHIVE)
kanso_configure_kit(kanso_FileManager)
target_link_libraries(kanso_FileManager PUBLIC kanso_tracker)

if(KANSO_LINK_PROGRAMS)
	add_executable(FileManager main.cpp)
	target_include_directories(FileManager PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/kits/tracker
	)
	kanso_configure_kit(FileManager)
	kanso_add_resources(FileManager Tracker.rdef)
endif()
