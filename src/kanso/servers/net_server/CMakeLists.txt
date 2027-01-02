add_library(kanso_net_server STATIC
	AutoconfigClient.cpp
	AutoconfigLooper.cpp
	DHCPClient.cpp
	NetServer.cpp
	FenceRefresh.cpp
	InterfaceNode.cpp
	NetworkStore.cpp
	NetworkTime.cpp
	Supplicant.cpp
	WifiNetworks.cpp
	${KANSO_SOURCE_DIR}/tools/SystemSettings.cpp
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

if(KANSO_BUILD_TESTS)
	add_executable(wifi_networks_test tests/wifi_networks_test.cpp
		WifiNetworks.cpp)
	target_include_directories(wifi_networks_test PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR})
	target_compile_features(wifi_networks_test PRIVATE cxx_std_17)
	add_test(NAME wifi_networks COMMAND wifi_networks_test)

	if(KANSO_LINK_PROGRAMS)
		add_executable(net_rules_test tests/net_rules_test.cpp)
		target_include_directories(net_rules_test PRIVATE
			${CMAKE_CURRENT_SOURCE_DIR}
			${KANSO_SOURCE_DIR}/libs/include/flat)
		target_compile_features(net_rules_test PRIVATE cxx_std_17)
		target_link_libraries(net_rules_test PRIVATE kanso_net_server)
		add_test(NAME net_rules COMMAND net_rules_test
			${CMAKE_CURRENT_SOURCE_DIR}/tests/fake-settings.py)
	endif()
endif()
