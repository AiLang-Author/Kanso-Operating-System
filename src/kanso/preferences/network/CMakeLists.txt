kanso_port_program(Network
    LIBS kanso_bnetapi
)

foreach(_target kanso_port_Network Network)
	if(TARGET ${_target})
		target_include_directories(${_target} PRIVATE
			${HAIKU_SOURCE_DIR}/headers/os/add-ons/network_settings
			${KANSO_SOURCE_DIR}/apps/networkstatus)
		target_sources(${_target} PRIVATE
			${KANSO_SOURCE_DIR}/apps/networkstatus/WirelessNetworkMenuItem.cpp
			${KANSO_SOURCE_DIR}/apps/networkstatus/RadioView.cpp
			${KANSO_SOURCE_DIR}/apps/networkstatus/WifiJoin.cpp)
	endif()
endforeach()
unset(_target)
