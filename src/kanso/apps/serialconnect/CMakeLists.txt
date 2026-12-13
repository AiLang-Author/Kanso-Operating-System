kanso_port_program(SerialConnect
    LIBS kanso_tracker_so kanso_vterm
)

# libvterm (libs/libvterm). LIBS links it into the program; this gives
# the compile its include directory.
foreach(_target kanso_port_SerialConnect SerialConnect)
	if(TARGET ${_target})
		target_link_libraries(${_target} PRIVATE kanso_vterm)
	endif()
endforeach()
unset(_target)
