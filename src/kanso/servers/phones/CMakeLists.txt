# The session program that keeps a Desktop folder for each paired phone.
# Linked in KansoShared.cmake, where the kits are.
if(TARGET kanso_bluetooth AND KANSO_LINK_PROGRAMS)
	add_executable(phone_server main.cpp PhoneServer.cpp)
	target_include_directories(phone_server PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/kits/bluetooth
	)
	kanso_add_resources(phone_server phone_server.rdef)
endif()
