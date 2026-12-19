kanso_port_program(Media
    LIBS kanso_media kanso_midi
)

# MidiSettingsView includes MidiSettings.h, which lives with the midi kit.
foreach(_target kanso_port_Media Media)
	if(TARGET ${_target})
		target_include_directories(${_target} PRIVATE
			${KANSO_SOURCE_DIR}/kits/midi)
	endif()
endforeach()
unset(_target)
