add_library(kanso_print STATIC
	PrintStore.cpp
	PrinterState.cpp
)
target_include_directories(kanso_print PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/libs/include/flat
)
kanso_configure_kit(kanso_print)
