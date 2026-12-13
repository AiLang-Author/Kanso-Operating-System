# libvterm 0.3.3 (MIT, see LICENSE), unmodified. One copy for every
# terminal in the tree: Terminal and SerialConnect link kanso_vterm.
add_library(kanso_vterm STATIC
	src/encoding.c
	src/keyboard.c
	src/mouse.c
	src/parser.c
	src/pen.c
	src/screen.c
	src/state.c
	src/unicode.c
	src/vterm.c
)
target_include_directories(kanso_vterm
	PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
	PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
set_target_properties(kanso_vterm PROPERTIES
	C_STANDARD 11
	C_STANDARD_REQUIRED ON
	POSITION_INDEPENDENT_CODE ON
)
