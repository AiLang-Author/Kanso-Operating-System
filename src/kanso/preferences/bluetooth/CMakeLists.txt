kanso_port_program(Bluetooth)
if(TARGET kanso_port_Bluetooth)
	target_include_directories(kanso_port_Bluetooth PRIVATE
		${KANSO_SOURCE_DIR}/kits/bluetooth)
endif()
if(TARGET Bluetooth)
	target_include_directories(Bluetooth PRIVATE
		${KANSO_SOURCE_DIR}/kits/bluetooth)
endif()
