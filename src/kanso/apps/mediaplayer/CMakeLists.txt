kanso_port_program(MediaPlayer
	PACKAGE_NET yes
	LIBS kanso_tracker_so kanso_translation_so)
file(GLOB _player_dirs LIST_DIRECTORIES true "${CMAKE_CURRENT_SOURCE_DIR}/*")
set(_player_includes "${CMAKE_CURRENT_SOURCE_DIR}")
foreach(_dir IN LISTS _player_dirs)
	if(IS_DIRECTORY "${_dir}")
		list(APPEND _player_includes "${_dir}")
		file(GLOB _nested LIST_DIRECTORIES true "${_dir}/*")
		foreach(_sub IN LISTS _nested)
			if(IS_DIRECTORY "${_sub}")
				list(APPEND _player_includes "${_sub}")
			endif()
		endforeach()
	endif()
endforeach()
target_include_directories(kanso_port_MediaPlayer BEFORE PRIVATE
	${_player_includes}
	${HAIKU_SOURCE_DIR}/headers/libs/agg)
if(TARGET MediaPlayer)
	target_link_libraries(MediaPlayer PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	add_dependencies(MediaPlayer kanso_media)
	target_include_directories(MediaPlayer BEFORE PRIVATE
		${_player_includes}
		${HAIKU_SOURCE_DIR}/headers/libs/agg)
endif()
