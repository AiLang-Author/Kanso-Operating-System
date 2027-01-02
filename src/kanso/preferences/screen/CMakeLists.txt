kanso_port_program(Screen
)

# GTF timing. The rest of libaccelerantscommon is EDID and i2c, which this
# panel does not call. Mode changes still go through BScreen::SetMode, and
# the framebuffer returns B_NOT_SUPPORTED.
set(_timing
	${HAIKU_SOURCE_DIR}/src/add-ons/accelerants/common/compute_display_timing.cpp)
# Screen (the linked program) exists only with KANSO_LINK_PROGRAMS.
set(_targets kanso_port_Screen)
if(TARGET Screen)
	list(APPEND _targets Screen)
endif()
foreach(_target ${_targets})
	target_sources(${_target} PRIVATE ${_timing})
	target_include_directories(${_target} PRIVATE
		${HAIKU_SOURCE_DIR}/headers/private/graphics/common
		# MonitorArrange.h, the rules app_server lays monitors out by
		${CMAKE_CURRENT_SOURCE_DIR}/../../servers/app_server)
endforeach()
unset(_timing)
unset(_target)
unset(_targets)
