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
	jail_nonet.cpp)
target_compile_features(kanso-jaild PRIVATE cxx_std_17)
target_compile_options(kanso-jaild PRIVATE -Wall -Wextra)
target_include_directories(kanso-jaild PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# GMP plugins are downloaded into the Iceweasel home, which stays noexec.
# Preloaded into that jail only. Not a browser patch. The installed
# library uses the prefix in gmp_fence.h. Tests include a header so the
# prefix is a string literal; a -D of a path is not, because the shell
# eats the quotes.
add_library(kanso-gmp-fence SHARED gmp_fence.c gmp_fence_preload.c gmp_fence_fstatat.c)
target_compile_options(kanso-gmp-fence PRIVATE -Wall -Wextra -fvisibility=hidden)
target_link_libraries(kanso-gmp-fence PRIVATE ${CMAKE_DL_LIBS})
target_link_options(kanso-gmp-fence PRIVATE
	"-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/gmp_fence.map")
set_target_properties(kanso-gmp-fence PROPERTIES
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	set(KANSO_GMP_FENCE_TEST_PREFIX
		"${CMAKE_CURRENT_BINARY_DIR}/fence-home/.config/mozilla/firefox")
	file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gmp_fence_test_prefix.h"
		"#define KANSO_GMP_FENCE_PREFIX \"${KANSO_GMP_FENCE_TEST_PREFIX}\"\n")
	set(KANSO_GMP_FENCE_TEST_INCLUDE
		"-include${CMAKE_CURRENT_BINARY_DIR}/gmp_fence_test_prefix.h")

	add_executable(kanso-gmp-fence-test gmp_fence_test.c gmp_fence.c)
	target_compile_options(kanso-gmp-fence-test PRIVATE -Wall -Wextra
		${KANSO_GMP_FENCE_TEST_INCLUDE})
	target_link_libraries(kanso-gmp-fence-test PRIVATE ${CMAKE_DL_LIBS})

	add_library(kanso-gmp-fence-testpreload SHARED gmp_fence.c gmp_fence_preload.c
		gmp_fence_fstatat.c)
	target_compile_options(kanso-gmp-fence-testpreload PRIVATE -Wall -Wextra
		-fvisibility=hidden ${KANSO_GMP_FENCE_TEST_INCLUDE})
	target_link_libraries(kanso-gmp-fence-testpreload PRIVATE ${CMAKE_DL_LIBS})
	target_link_options(kanso-gmp-fence-testpreload PRIVATE
		"-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/gmp_fence.map")

	add_executable(kanso-gmp-fence-preload-test gmp_fence_preload_test.c)
	target_compile_options(kanso-gmp-fence-preload-test PRIVATE -Wall -Wextra
		${KANSO_GMP_FENCE_TEST_INCLUDE})
	target_link_libraries(kanso-gmp-fence-preload-test PRIVATE ${CMAKE_DL_LIBS})

	# sh, not an exec of the script: the source tree lives on a noexec mount.
	add_test(NAME gmp_fence
		COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/gmp_fence_test.sh
			$<TARGET_FILE:kanso-gmp-fence-test>
			$<TARGET_FILE:kanso-gmp-fence-preload-test>
			$<TARGET_FILE:kanso-gmp-fence-testpreload>)
endif()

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

add_executable(kanso-jailrun kanso-jailrun.cpp)
target_link_libraries(kanso-jailrun PRIVATE kanso)
target_compile_options(kanso-jailrun PRIVATE -Wall -Wextra)

add_subdirectory(kpac)
add_subdirectory(kpac-activate)
