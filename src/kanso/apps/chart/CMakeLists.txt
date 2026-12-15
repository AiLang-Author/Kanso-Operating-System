kanso_port_program(Chart)
if(TARGET Chart)
	target_link_libraries(Chart PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	add_dependencies(Chart kanso_media)
endif()
