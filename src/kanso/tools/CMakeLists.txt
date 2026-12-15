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
if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_test(NAME gl_coldplug
		COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/coldplug_test.sh
			$<TARGET_FILE:kanso-coldplug>)
endif()


# JAIL-001: the jail launcher, the hostile probe, and a load_image runner.
# The launcher and the probe use glibc only.
add_executable(kanso-jaild kanso-jaild.cpp jail_share.cpp)
target_compile_features(kanso-jaild PRIVATE cxx_std_17)
target_compile_options(kanso-jaild PRIVATE -Wall -Wextra)

# jaild's share sequence, run by init_ftk against the kernel view.
add_executable(kanso-jailshare-check kanso-jailshare-check.cpp jail_share.cpp)
target_compile_features(kanso-jailshare-check PRIVATE cxx_std_17)
target_compile_options(kanso-jailshare-check PRIVATE -Wall -Wextra)

add_executable(kanso-jailprobe kanso-jailprobe.cpp)
target_compile_features(kanso-jailprobe PRIVATE cxx_std_17)
target_compile_options(kanso-jailprobe PRIVATE -Wall -Wextra)

# DEV MODE's switch: asks PID 1's account gate with the account's password.
add_executable(kanso-dev kanso-dev.cpp)
target_compile_features(kanso-dev PRIVATE cxx_std_17)
target_compile_options(kanso-dev PRIVATE -Wall -Wextra)

add_executable(kanso-jailrun kanso-jailrun.cpp)
target_link_libraries(kanso-jailrun PRIVATE kanso)
target_compile_options(kanso-jailrun PRIVATE -Wall -Wextra)

add_subdirectory(kpac)
add_subdirectory(kpac-activate)
