add_library(kanso_net_server STATIC
	AutoconfigClient.cpp
	AutoconfigLooper.cpp
	DHCPClient.cpp
	NetServer.cpp
	Supplicant.cpp
)
target_include_directories(kanso_net_server PUBLIC
	${CMAKE_CURRENT_SOURCE_DIR}
)
target_include_directories(kanso_net_server PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/network/libnetapi
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
)
kanso_configure_kit(kanso_net_server)
target_link_libraries(kanso_net_server PUBLIC kanso_network)

if(KANSO_LINK_PROGRAMS)
	add_executable(net_server main.cpp)
	target_include_directories(net_server PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat
	)
	target_compile_features(net_server PRIVATE cxx_std_17)
	kanso_add_resources(net_server net_server.rdef)
endif()
