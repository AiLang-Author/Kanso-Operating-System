kanso_port_program(CodyCam
	PACKAGE_NET yes
	LIBS kanso_bnetapi kanso_translation_so)
if(TARGET CodyCam)
	target_link_libraries(CodyCam PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	add_dependencies(CodyCam kanso_media)
endif()
