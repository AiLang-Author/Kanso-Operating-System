kanso_port_program(MediaRecorder LIBS kanso_tracker_so)
if(TARGET MediaRecorder)
	target_include_directories(MediaRecorder PRIVATE
		${KANSO_SOURCE_DIR}/servers/media/camera)
	target_link_libraries(MediaRecorder PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	add_dependencies(MediaRecorder kanso_media)
endif()
if(TARGET kanso_port_MediaRecorder)
	target_include_directories(kanso_port_MediaRecorder PRIVATE
		${KANSO_SOURCE_DIR}/servers/media/camera)
endif()
