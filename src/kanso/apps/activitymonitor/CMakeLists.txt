kanso_port_program(ActivityMonitor
    LIBS kanso_tracker_so kanso_bnetapi
)
# The media kit defines BMediaRoster and live_node_info. Link the archive
# file, not the kanso_media target: that target's public kanso_interface
# would pull a second copy of the interface kit beside libbe.
if(TARGET ActivityMonitor)
	target_link_libraries(ActivityMonitor PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	# Linked by file path, so the build needs the order spelled out.
	add_dependencies(ActivityMonitor kanso_media)
endif()
