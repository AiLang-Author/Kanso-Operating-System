kanso_port_program(Printers LIBS kanso_print)
if(TARGET kanso_port_Printers)
	target_include_directories(kanso_port_Printers PRIVATE
		${KANSO_SOURCE_DIR}/kits/print)
endif()
if(TARGET Printers)
	target_include_directories(Printers PRIVATE
		${KANSO_SOURCE_DIR}/kits/print)
endif()
