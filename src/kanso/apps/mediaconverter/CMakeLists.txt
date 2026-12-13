kanso_port_program(MediaConverter)
# The shared module exists only when programs are linked. The archive file
# avoids pulling kanso_media's public interface kit in beside libbe.
if(TARGET MediaConverter)
	target_link_libraries(MediaConverter PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	# Linked by file path, so the build needs the order spelled out.
	add_dependencies(MediaConverter kanso_media)
endif()
