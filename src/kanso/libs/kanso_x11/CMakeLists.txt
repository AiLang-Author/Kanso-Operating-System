# In-process Xlib. Each X toplevel is a BWindow, so app_server draws the
# chrome. Plugin editors (LV2, CLAP, VST3, VST2) are the same kind of window.
add_library(kanso_x11 STATIC
	src/Shim.cpp
	src/Plugin.cpp
)
target_include_directories(kanso_x11
	PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
	PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
	PRIVATE ${KANSO_SOURCE_DIR}/libs/include/flat
)
kanso_configure_kit(kanso_x11)
