function(kanso_tool name)
	add_executable(${name} ${name}.cpp)
	target_link_libraries(${name} PRIVATE kanso_hw)
	target_compile_features(${name} PRIVATE cxx_std_17)
	target_compile_options(${name} PRIVATE -Wall -Wextra)
endfunction()

kanso_tool(kanso-fbtest)
kanso_tool(kanso-evtest)
kanso_tool(kanso-hwdemo)

add_executable(kanso-coldplug kanso-coldplug.c)
target_compile_options(kanso-coldplug PRIVATE -Wall -Wextra)

add_executable(kanso-disk kanso-disk.c)
target_compile_options(kanso-disk PRIVATE -Wall -Wextra)

# Power profiles: the root service and its command-line client.
add_executable(kanso-power kanso-power.cpp SystemSettings.cpp)
target_include_directories(kanso-power PRIVATE ${KANSO_SOURCE_DIR}/libs/include)
target_compile_features(kanso-power PRIVATE cxx_std_17)
target_compile_options(kanso-power PRIVATE -Wall -Wextra)
if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_test(NAME power_profiles
		COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/power_test.sh
			$<TARGET_FILE:kanso-power>)
endif()

# Host-run compiler for the text keymaps. The image build compiles it
# again with HOSTCC (see tools/keymap/build-keymaps.sh); this target is
# the copy that lands on the guest.
add_executable(kanso-keymap keymap/keymap.c)
target_compile_options(kanso-keymap PRIVATE -Wall -Wextra -Werror)
if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_test(NAME gl_coldplug
		COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/coldplug_test.sh
			$<TARGET_FILE:kanso-coldplug>)
endif()


# JAIL-001: the jail launcher, the hostile probe, and a load_image runner.
# The launcher and the probe use glibc only.
add_executable(kanso-jaild kanso-jaild.cpp kanso-jaild-cli.cpp jail_share.cpp
	jail_nonet.cpp jail_fence.cpp jail_builtin.cpp jail_gpu.cpp)
target_compile_features(kanso-jaild PRIVATE cxx_std_17)
target_compile_options(kanso-jaild PRIVATE -Wall -Wextra)
target_include_directories(kanso-jaild PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(kanso-nonet-check kanso-nonet-check.cpp jail_nonet.cpp)
add_executable(kanso-cli-run kanso-cli-run.cpp jail_nonet.cpp)
target_compile_features(kanso-cli-run PRIVATE cxx_std_17)
target_compile_options(kanso-cli-run PRIVATE -Wall -Wextra)
target_include_directories(kanso-cli-run PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(kanso-nonet-check PRIVATE cxx_std_17)
target_compile_options(kanso-nonet-check PRIVATE -Wall -Wextra)
target_include_directories(kanso-nonet-check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_test(NAME nonet_seccomp COMMAND kanso-nonet-check)
endif()

if(KANSO_LINK_PROGRAMS)
	add_executable(kanso-nonet-probe kanso-nonet-probe.cpp)
	target_include_directories(kanso-nonet-probe PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat)
	target_compile_features(kanso-nonet-probe PRIVATE cxx_std_17)
	target_compile_options(kanso-nonet-probe PRIVATE -Wall -Wextra)
	# Not a Deskbar program. kanso-stage.sh copies kanso-bin, not this directory.
	set_target_properties(kanso-nonet-probe PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
endif()

# jaild's share sequence, run by init_ftk against the kernel view.
add_executable(kanso-jailshare-check kanso-jailshare-check.cpp jail_share.cpp)
target_compile_features(kanso-jailshare-check PRIVATE cxx_std_17)
target_compile_options(kanso-jailshare-check PRIVATE -Wall -Wextra)

add_executable(kanso-jailprobe kanso-jailprobe.cpp)
target_compile_features(kanso-jailprobe PRIVATE cxx_std_17)
target_compile_options(kanso-jailprobe PRIVATE -Wall -Wextra)

# VS Code's window: the program of the vscode catalog row.
add_executable(kanso-vscode-window kanso-vscode-window.cpp jail_fence.cpp)
target_compile_features(kanso-vscode-window PRIVATE cxx_std_17)
target_compile_options(kanso-vscode-window PRIVATE -Wall -Wextra)
target_include_directories(kanso-vscode-window PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR})

# DEV MODE's switch: asks PID 1's account gate with the account's password.
add_executable(kanso-dev kanso-dev.cpp)

# The per-account switch for self-installed command-line tools.
add_executable(kanso-tools kanso-tools.cpp)

# Store command-line packages. argv[0] is the command name. The program
# runs in jaild's CLI profile; this process only relays the terminal.
add_executable(kpac-cli kpac-cli.cpp)
target_compile_features(kpac-cli PRIVATE cxx_std_17)
target_compile_options(kpac-cli PRIVATE -Wall -Wextra)

if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_executable(kanso-cli-jail-check kanso-cli-jail-check.cpp
		kanso-jaild-cli.cpp jail_share.cpp jail_nonet.cpp)
	target_compile_features(kanso-cli-jail-check PRIVATE cxx_std_17)
	target_compile_options(kanso-cli-jail-check PRIVATE -Wall -Wextra)
	target_include_directories(kanso-cli-jail-check PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR})
endif()
target_compile_features(kanso-dev PRIVATE cxx_std_17)
target_compile_options(kanso-dev PRIVATE -Wall -Wextra)
target_compile_features(kanso-tools PRIVATE cxx_std_17)
target_compile_options(kanso-tools PRIVATE -Wall -Wextra)

add_executable(kanso-lan kanso-lan.cpp)
target_compile_features(kanso-lan PRIVATE cxx_std_17)
target_compile_options(kanso-lan PRIVATE -Wall -Wextra)

add_executable(kanso-net-once kanso-net-once.cpp)
target_compile_features(kanso-net-once PRIVATE cxx_std_17)
target_compile_options(kanso-net-once PRIVATE -Wall -Wextra)

if(KANSO_BUILD_TESTS AND TARGET GTest::gtest_main)
	add_executable(kanso_jail_fence_tests
		tests/JailFenceTest.cpp tests/JailBuiltinTest.cpp
		tests/JailGpuTest.cpp jail_fence.cpp jail_builtin.cpp jail_gpu.cpp)
	target_include_directories(kanso_jail_fence_tests PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR})
	target_compile_features(kanso_jail_fence_tests PRIVATE cxx_std_17)
	target_link_libraries(kanso_jail_fence_tests PRIVATE GTest::gtest_main)
	gtest_discover_tests(kanso_jail_fence_tests)
endif()

add_executable(kanso-jailrun kanso-jailrun.cpp)
target_link_libraries(kanso-jailrun PRIVATE kanso)
target_compile_options(kanso-jailrun PRIVATE -Wall -Wextra)

add_subdirectory(kpac)
add_subdirectory(kpac-activate)
