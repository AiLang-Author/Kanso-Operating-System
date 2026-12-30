# libkanso: Kanso's replacement for Kanso's libroot. Implements the Kanso
# kernel-facing API (OS.h, image.h, fs_attr.h, _kern_* ...) on Linux + glibc.
#
# One subdirectory per lane. Each lane owns its directory and its tests; the
# globs below pick up new files, so lanes never edit this file to add sources.
#   core/    shared infrastructure (IdTable, process args)
#   compat/  Bucket 0: existing Kanso libroot code built as-is
#   time/    L1: time, sleep, system info, debugger, misc runtime
#   thread/  L2: threads and teams
#   sync/    L3: semaphores and Kanso private locks
#   image/   L4: add-ons, find_directory/find_paths, local areas (area/)
#   area/    L4: process-local areas (memfd)
#   fs/      L5: _kern_* VFS, attributes, volumes, node monitoring
#   port/    L6: ports and the IPC transport (docs/plan/IPC_TRANSPORT.md)

set(KANSO_LANES core compat time thread sync image area fs port device)

set(LIBKANSO_SOURCES)
foreach(lane ${KANSO_LANES})
	file(GLOB_RECURSE lane_sources CONFIGURE_DEPENDS
		${CMAKE_CURRENT_SOURCE_DIR}/${lane}/*.cpp
		${CMAKE_CURRENT_SOURCE_DIR}/${lane}/*.c)
	list(FILTER lane_sources EXCLUDE REGEX "/tests/")
	list(APPEND LIBKANSO_SOURCES ${lane_sources})
endforeach()

# BJoystick opens its device through Init, with the code the servers use.
list(APPEND LIBKANSO_SOURCES ${KANSO_SOURCE_DIR}/libs/hw/DeviceBroker.cpp)
set_source_files_properties(${KANSO_SOURCE_DIR}/libs/hw/DeviceBroker.cpp
	PROPERTIES COMPILE_OPTIONS "-fvisibility=hidden")

add_library(kanso SHARED ${LIBKANSO_SOURCES})
set_target_properties(kanso PROPERTIES OUTPUT_NAME kanso)
target_include_directories(kanso
	PUBLIC ${KANSO_SOURCE_DIR}/libs/include/flat
	PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
	PRIVATE ${KANSO_SOURCE_DIR}/libs/hw
	PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/compat/include)
target_compile_features(kanso PUBLIC cxx_std_17)
target_compile_options(kanso PRIVATE -Wall -Wextra -Wno-multichar)
# Every symbol in libkanso must resolve against glibc (or another lane).
target_link_options(kanso PRIVATE -Wl,-z,defs)

if(KANSO_BUILD_TESTS AND TARGET GTest::gtest_main)
	file(GLOB_RECURSE LIBKANSO_TESTS CONFIGURE_DEPENDS
		${CMAKE_CURRENT_SOURCE_DIR}/*/tests/*.cpp)
	# The add-on is its own MODULE. The libbe hook test needs kanso_app and
	# stays out until that link succeeds (see image/tests/libbe/).
	# repl/ is repl_kit_tests (it links libbe). probe/ is the ported app.
	list(FILTER LIBKANSO_TESTS EXCLUDE REGEX "/tests/(libbe|addon|repl|probe)/")
	# These link kanso_app (or have their own main). They are not libkanso sources.
	list(FILTER LIBKANSO_TESTS EXCLUDE REGEX "/port/tests/(IpcKitTest|ipc_helper|LooperTest|ipc_transport_helper|LinkMemfdTest|l6_link_helper)\\.cpp$")
	add_executable(libkanso_tests ${LIBKANSO_TESTS})
	target_include_directories(libkanso_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
	target_link_libraries(libkanso_tests PRIVATE kanso GTest::gtest_main)
	target_compile_options(libkanso_tests PRIVATE -Wall -Wextra -Wno-multichar)
	include(GoogleTest)
	# VfsSession tests serve the one abstract name libkanso dials,
	# \0kanso/filetree: two at once would answer each other's requests.
	gtest_discover_tests(libkanso_tests PROPERTIES RESOURCE_LOCK kanso_filetree_socket)

	# Replicant probe: a real kanso_port_program app, not a libkanso source.
	# GLOB_RECURSE also matches image/tests/probe and image/tests/repl;
	# the filter above keeps those out of libkanso_tests.
	if(KANSO_BUILD_KITS AND KANSO_LINK_PROGRAMS)
		add_subdirectory(image/tests/probe)
	endif()

	# Test helpers are named by file only and found next to the test binary
	# (core/tests/TestPaths.h), so the tests also run installed in the guest.

	# One test add-on. Not part of the library glob (nested past tests/).
	add_library(l4_test_addon MODULE
		${CMAKE_CURRENT_SOURCE_DIR}/image/tests/addon/TestAddOn.cpp)
	set_target_properties(l4_test_addon PROPERTIES
		PREFIX ""
		OUTPUT_NAME l4_test_addon)
	target_include_directories(l4_test_addon PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat)
	target_compile_features(l4_test_addon PRIVATE cxx_std_17)
	add_dependencies(libkanso_tests l4_test_addon)
	file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/l4_test_addon_path.h
		CONTENT "#define L4_TEST_ADDON \"$<TARGET_FILE_NAME:l4_test_addon>\"\n")
	target_include_directories(libkanso_tests PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

	# Fork/exec peer for SendToPort, sealed memfd, find_port, and uid rejection.
	# Links libkanso only. The BMessage tests below cannot.
	add_executable(l6_transport_helper port/tests/ipc_transport_helper.cpp)
	target_include_directories(l6_transport_helper PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
	target_link_libraries(l6_transport_helper PRIVATE kanso)
	target_compile_features(l6_transport_helper PRIVATE cxx_std_17)
	target_compile_options(l6_transport_helper PRIVATE -Wall -Wextra -Wno-multichar)
	add_dependencies(libkanso_tests l6_transport_helper)
	target_compile_definitions(libkanso_tests PRIVATE
		"L6_TRANSPORT_HELPER=\"$<TARGET_FILE_NAME:l6_transport_helper>\"")

	# LinkSender memfd tests. Phase C removed the two area syscalls, so this
	# link is part of the default build. It does not run app_server.
	if(TARGET kanso_app AND TARGET kanso_interface AND TARGET kanso_locale
		AND TARGET kanso_shared AND TARGET kanso_icon AND TARGET kanso_agg)
		set(L6_LINK_INCLUDES
			${CMAKE_CURRENT_SOURCE_DIR}
			${KANSO_SOURCE_DIR}/libs/include/flat
			${KANSO_SOURCE_DIR}/kits/app
			${KANSO_SOURCE_DIR}/kits/support)
		set(L6_LINK_LIBS
			-Wl,--start-group
			kanso_interface kanso_app kanso_storage kanso_support
			kanso_locale kanso_shared kanso_icon kanso_agg
			-Wl,--end-group
			kanso icui18n icuuc icudata)
		add_executable(l6_link_helper port/tests/l6_link_helper.cpp)
		target_include_directories(l6_link_helper PRIVATE ${L6_LINK_INCLUDES})
		target_link_libraries(l6_link_helper PRIVATE ${L6_LINK_LIBS})
		target_compile_features(l6_link_helper PRIVATE cxx_std_17)
		target_compile_options(l6_link_helper PRIVATE -Wall -Wextra -Wno-multichar)

		add_executable(l6_link_tests port/tests/LinkMemfdTest.cpp)
		target_include_directories(l6_link_tests PRIVATE ${L6_LINK_INCLUDES})
		target_compile_definitions(l6_link_tests PRIVATE
			"L6_LINK_HELPER=\"$<TARGET_FILE_NAME:l6_link_helper>\"")
		target_link_libraries(l6_link_tests PRIVATE ${L6_LINK_LIBS} GTest::gtest_main)
		target_compile_features(l6_link_tests PRIVATE cxx_std_17)
		target_compile_options(l6_link_tests PRIVATE -Wall -Wextra -Wno-multichar)
		gtest_discover_tests(l6_link_tests)
		add_dependencies(l6_link_tests l6_link_helper)
	endif()

	# l6_ipc_helper, l6_ipc_tests, and l6_looper_tests stay out of the default
	# build. -DL6_LINK_APP_KIT=ON links the BMessage and BLooper tests.
	option(L6_LINK_APP_KIT "Link L6 BMessage and BLooper tests" OFF)
	if(L6_LINK_APP_KIT AND TARGET kanso_app AND TARGET kanso_interface
		AND TARGET kanso_locale AND TARGET kanso_shared AND TARGET kanso_icon
		AND TARGET kanso_agg)
		set(L6_KIT_INCLUDES
			${CMAKE_CURRENT_SOURCE_DIR}
			${KANSO_SOURCE_DIR}/libs/include/flat
			${KANSO_SOURCE_DIR}/kits/app
			${KANSO_SOURCE_DIR}/kits/support)
		set(L6_KIT_LIBS
			-Wl,--start-group
			kanso_interface kanso_app kanso_storage kanso_support
			kanso_locale kanso_shared kanso_icon kanso_agg
			-Wl,--end-group
			kanso icui18n icuuc icudata)
		add_executable(l6_ipc_helper port/tests/ipc_helper.cpp)
		target_include_directories(l6_ipc_helper PRIVATE ${L6_KIT_INCLUDES})
		target_link_libraries(l6_ipc_helper PRIVATE ${L6_KIT_LIBS})
		target_compile_options(l6_ipc_helper PRIVATE -Wall -Wextra -Wno-multichar)

		add_executable(l6_ipc_tests port/tests/IpcKitTest.cpp)
		target_include_directories(l6_ipc_tests PRIVATE ${L6_KIT_INCLUDES})
		target_compile_definitions(l6_ipc_tests PRIVATE
			"L6_IPC_HELPER=\"$<TARGET_FILE_NAME:l6_ipc_helper>\"")
		target_link_libraries(l6_ipc_tests PRIVATE ${L6_KIT_LIBS} GTest::gtest_main)
		target_compile_options(l6_ipc_tests PRIVATE -Wall -Wextra -Wno-multichar)
		gtest_discover_tests(l6_ipc_tests)

		add_executable(l6_looper_tests port/tests/LooperTest.cpp)
		target_include_directories(l6_looper_tests PRIVATE ${L6_KIT_INCLUDES})
		target_link_libraries(l6_looper_tests PRIVATE ${L6_KIT_LIBS} GTest::gtest_main)
		target_compile_options(l6_looper_tests PRIVATE -Wall -Wextra -Wno-multichar)
		gtest_discover_tests(l6_looper_tests)
	endif()
endif()
