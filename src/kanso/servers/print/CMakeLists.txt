add_library(kanso_print_server STATIC
	PrintServerApp.cpp
	PrintDialogs.cpp
	JobRenderer.cpp
	JobWorker.cpp
	${KANSO_SOURCE_DIR}/kits/print/PdfPages.cpp
)
target_include_directories(kanso_print_server PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
)
target_link_libraries(kanso_print_server PUBLIC kanso_print)
kanso_configure_kit(kanso_print_server)

if(KANSO_LINK_PROGRAMS)
	add_executable(print_server main.cpp)
	target_include_directories(print_server PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat
	)
	kanso_add_resources(print_server print_server.rdef)

	add_executable(print_check print_check.cpp)
	target_include_directories(print_check PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
	)
endif()
