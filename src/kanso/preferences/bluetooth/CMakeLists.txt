if(NOT TARGET kanso_bluetooth)
	message(STATUS "The Bluetooth preferences need the Bluetooth Kit; not built.")
	return()
endif()
kanso_port_program(Bluetooth LIBS kanso_btkit kanso_tracker_so)
if(TARGET kanso_port_Bluetooth)
	target_include_directories(kanso_port_Bluetooth PRIVATE
		${KANSO_SOURCE_DIR}/kits/bluetooth
		${KANSO_SOURCE_DIR}/servers/phones)
endif()
if(TARGET Bluetooth)
	target_include_directories(Bluetooth PRIVATE
		${KANSO_SOURCE_DIR}/kits/bluetooth
		${KANSO_SOURCE_DIR}/servers/phones)
endif()
