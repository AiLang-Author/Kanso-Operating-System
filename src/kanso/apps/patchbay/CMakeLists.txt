kanso_port_program(PatchBay)
if(TARGET PatchBay)
	find_library(KANSO_ASOUND asound REQUIRED)
	target_link_libraries(PatchBay PRIVATE
		$<TARGET_FILE:kanso_midi>
		${KANSO_ASOUND})
	add_dependencies(PatchBay kanso_midi)
endif()
