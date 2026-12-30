find_package(PkgConfig REQUIRED)

add_library(kanso_opengl STATIC GLView.cpp)
target_include_directories(kanso_opengl PUBLIC
	${KANSO_SOURCE_DIR}/libs/include/flat)
kanso_configure_kit(kanso_opengl)

add_library(kanso_glu STATIC GLU.cpp)
target_include_directories(kanso_glu PUBLIC
	${KANSO_SOURCE_DIR}/libs/include/flat)
kanso_configure_kit(kanso_glu)

# Host links the installed Mesa. The guest image has libglapi and libEGL
# (GLX is off, so there is no Mesa libGL.so). Desktop gl* stubs are
# generated from the same Mesa that built that libglapi, and libGL.so
# exports them next to BGLView. The slot numbers have to match.
set(KANSO_MESA_SRC "/home/bob/kanso-br/build/mesa3d-24.0.0" CACHE PATH
	"Mesa tree whose glapi slots match the guest libglapi")
if(CMAKE_CROSSCOMPILING)
	set(KANSO_GL_DRIVER_LIBS glapi EGL CACHE INTERNAL
		"Mesa libraries a GL app links besides libGL.so")
	set(_mesa_script "${KANSO_MESA_SRC}/src/mapi/mapi_abi.py")
	set(_mesa_xml "${KANSO_MESA_SRC}/src/mapi/glapi/gen/gl_and_es_API.xml")
	if(EXISTS "${_mesa_script}" AND EXISTS "${_mesa_xml}"
			AND EXISTS "${KANSO_MESA_SRC}/src/mapi/entry.c")
		set(_mapi_h "${CMAKE_CURRENT_BINARY_DIR}/glapi_mapi_tmp.h")
		add_custom_command(
			OUTPUT "${_mapi_h}"
			COMMAND /bin/sh -c
				"python3 '${_mesa_script}' --printer glapi '${_mesa_xml}' > '${_mapi_h}'"
			DEPENDS "${_mesa_script}" "${_mesa_xml}"
			VERBATIM)
		add_custom_target(kanso_gl_mapi DEPENDS "${_mapi_h}")
		add_library(kanso_gl_entries STATIC
			"${KANSO_MESA_SRC}/src/mapi/entry.c")
		add_dependencies(kanso_gl_entries kanso_gl_mapi)
		set_target_properties(kanso_gl_entries PROPERTIES
			POSITION_INDEPENDENT_CODE ON)
		target_compile_definitions(kanso_gl_entries PRIVATE
			MAPI_MODE_BRIDGE
			"MAPI_ABI_HEADER=\"${_mapi_h}\""
			HAVE_ENDIAN_H
			HAVE_PTHREAD
			HAVE_STRUCT_TIMESPEC
			_GNU_SOURCE)
		target_include_directories(kanso_gl_entries PRIVATE
			"${KANSO_MESA_SRC}/src"
			"${KANSO_MESA_SRC}/src/mapi"
			"${KANSO_MESA_SRC}/include")
	else()
		message(WARNING
			"Kanso GL: Mesa entry source not found at ${KANSO_MESA_SRC}; GLTeapot will not be built")
	endif()
else()
	find_library(KANSO_MESA_GL GL)
	find_library(KANSO_MESA_EGL EGL)
	if(KANSO_MESA_GL AND KANSO_MESA_EGL)
		set(KANSO_GL_DRIVER_LIBS ${KANSO_MESA_GL} ${KANSO_MESA_EGL} CACHE INTERNAL
			"Mesa libraries a GL app links besides libGL.so")
	endif()
endif()
