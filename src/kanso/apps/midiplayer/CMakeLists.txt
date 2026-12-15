kanso_port_program(MidiPlayer)
if(TARGET MidiPlayer)
	find_library(KANSO_ASOUND asound REQUIRED)
	target_link_libraries(MidiPlayer PRIVATE
		$<TARGET_FILE:kanso_midi>
		${KANSO_ASOUND}
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	add_dependencies(MidiPlayer kanso_midi kanso_media)
endif()
