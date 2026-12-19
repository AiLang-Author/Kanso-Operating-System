kanso_port_program(X11Chrome
	LIBS kanso_x11
	OUTPUT_NAME X11Chrome
)

set(x11_inc ${KANSO_SOURCE_DIR}/libs/kanso_x11/include)
target_include_directories(kanso_port_X11Chrome PRIVATE ${x11_inc})
if(TARGET X11Chrome)
	target_include_directories(X11Chrome PRIVATE ${x11_inc})
endif()
