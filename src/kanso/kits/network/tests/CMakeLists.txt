# Tests are shared libraries opened RTLD_LAZY. Linking them into a normal
# executable fails: the other kits still reference symbols owned by lanes
# that have not landed, and the dynamic loader rejects an executable with
# those relocations. GTest is a static archive; it has to be PIC to land
# in that library.
if(TARGET gtest)
	set_target_properties(gtest PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

# driver_settings.cpp is the libkanso parser BNetworkSettings already calls.
# kanso_network_tests does not link libkanso, so this one file is compiled in.
set(_kanso_driver_settings
	${KANSO_SOURCE_DIR}/libs/libkanso/compat/driver_settings.cpp)

add_library(kanso_network_tests SHARED
	HostTest.cpp
	AddressTest.cpp
	NetAddressTest.cpp
	NetBufferTest.cpp
	WpaTest.cpp
	TlsTest.cpp
	StatsTest.cpp
	WirelessServerTest.cpp
	RunTests.cpp
	KitPlaceholders.cpp
	LoadStubs.cpp
	${_kanso_driver_settings}
)
add_library(kanso_network_netns_tests SHARED
	NetnsTest.cpp
	ServerTest.cpp
	RunTests.cpp
	KitPlaceholders.cpp
)

set(_kanso_network_test_includes
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/network/libnetapi
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
)

foreach(_target kanso_network_tests kanso_network_netns_tests)
	target_link_libraries(${_target} PRIVATE kanso_network kanso_net_server GTest::gtest)
	target_include_directories(${_target} PRIVATE ${_kanso_network_test_includes})
	target_compile_features(${_target} PRIVATE cxx_std_17)
	target_compile_options(${_target} PRIVATE -Wno-multichar)
	target_link_options(${_target} PRIVATE
		-Wl,--allow-shlib-undefined
		-Wl,-z,lazy
		-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/libbe.versions)
endforeach()

target_compile_definitions(kanso_network_tests PRIVATE
	KANSO_FAKE_SETTINGS_BIN="${KANSO_SOURCE_DIR}/servers/net_server/tests/fake-settings.py")

# Network events go to their targets through ports, and NetnsTest receives
# them. That takes the real libkanso, not the stand-ins in LoadStubs.cpp.
target_link_libraries(kanso_network_netns_tests PRIVATE kanso)

function(kanso_network_test_runner runner library)
	add_executable(${runner} runner.cpp)
	target_compile_features(${runner} PRIVATE cxx_std_17)
	target_compile_definitions(${runner} PRIVATE
		KANSO_TEST_LIB="$<TARGET_FILE:${library}>")
	target_link_libraries(${runner} PRIVATE ${CMAKE_DL_LIBS})
	add_dependencies(${runner} ${library})
endfunction()

kanso_network_test_runner(kanso_network_test_runner kanso_network_tests)
kanso_network_test_runner(kanso_network_netns_runner kanso_network_netns_tests)

include(GoogleTest)
gtest_discover_tests(kanso_network_test_runner
	PROPERTIES ENVIRONMENT "LD_LIBRARY_PATH=${CMAKE_BINARY_DIR}/src/kanso/kits/network/tests"
)

# The netns runner must not be discovered: ctest would run it on the host
# network. run-netns.sh enters a private namespace or skips.
add_test(NAME NET_netns
	COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/run-netns.sh
		$<TARGET_FILE:kanso_network_netns_runner>)

# Needs the threads that LoadStubs.cpp leaves out, so it links the shared
# libraries.
add_executable(socket_messenger_tests SocketMessengerTest.cpp)
target_include_directories(socket_messenger_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(socket_messenger_tests PRIVATE
	kanso_bnetapi kanso_be kanso GTest::gtest_main)
target_compile_options(socket_messenger_tests PRIVATE -Wno-multichar)
target_compile_features(socket_messenger_tests PRIVATE cxx_std_17)
gtest_discover_tests(socket_messenger_tests DISCOVERY_MODE PRE_TEST)
