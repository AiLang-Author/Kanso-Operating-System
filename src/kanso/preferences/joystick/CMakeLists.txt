# The window. The add-on below sends the keys; input_server loads it.
kanso_port_program(JoystickSetup EXCLUDE JoystickDevice.cpp)

kanso_port_addon(JoystickSetupDevice
	KIND devices
	SOURCES
		JoystickDevice.cpp
		Controls.cpp
)

# Runs on Kanso. Prints what failed and returns 0 when nothing did.
if(KANSO_LINK_PROGRAMS)
	add_executable(joystick_check EXCLUDE_FROM_ALL
		tests/ControlsTest.cpp Controls.cpp)
	target_include_directories(joystick_check PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat)
endif()
