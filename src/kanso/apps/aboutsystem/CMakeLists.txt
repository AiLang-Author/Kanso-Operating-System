kanso_port_program(AboutSystem
    LIBS kanso_translation_so z
)

# The graphics card's name, read the way the device list does it.
foreach(_target kanso_port_AboutSystem AboutSystem)
	if(TARGET ${_target})
		target_include_directories(${_target} PRIVATE
			${KANSO_SOURCE_DIR}/apps/devices)
		target_sources(${_target} PRIVATE
			${KANSO_SOURCE_DIR}/apps/devices/SysfsDevices.cpp)
	endif()
endforeach()
unset(_target)
