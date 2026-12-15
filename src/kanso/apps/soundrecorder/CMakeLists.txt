kanso_port_program(SoundRecorder LIBS kanso_tracker_so)
if(TARGET SoundRecorder)
	target_link_libraries(SoundRecorder PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	add_dependencies(SoundRecorder kanso_media)
endif()
