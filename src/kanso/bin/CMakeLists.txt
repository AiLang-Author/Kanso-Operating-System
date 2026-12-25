# Kanso command-line tools that Kanso ships in /usr/bin.
# resattr and mimeset build the MIME database at boot
# (scripts/kanso-bootattrs.sh, run by AOS Init).
if(NOT KANSO_LINK_PROGRAMS)
	return()
endif()

add_executable(resattr resattr/resattr.cpp)
kanso_program(resattr)
target_include_directories(resattr PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat)
target_link_libraries(resattr PRIVATE kanso_be kanso)

add_executable(mimeset mimeset/mimeset.cpp)
kanso_program(mimeset)
target_include_directories(mimeset PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/storage)
target_link_libraries(mimeset PRIVATE kanso_be kanso)
kanso_add_resources(mimeset mimeset/mimeset.rdef)

# Executables only. A static archive under build/src/kanso would be
# whole-archived by link_probe and its undefined symbols would count.
function(kanso_cli_tool name)
	cmake_parse_arguments(TOOL "" "" "LIBS;RDEFS" ${ARGN})
	file(GLOB sources CONFIGURE_DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/${name}/*.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/${name}/*.c")
	if(NOT sources)
		message(FATAL_ERROR "kanso_cli_tool(${name}): no sources")
	endif()
	add_executable(${name} ${sources})
	set_target_properties(${name} PROPERTIES LINKER_LANGUAGE CXX)
	foreach(src IN LISTS sources)
		if(src MATCHES "\\.c$")
			set_source_files_properties("${src}" PROPERTIES LANGUAGE CXX)
		endif()
	endforeach()
	kanso_program(${name})
	target_include_directories(${name} PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/libs/include/kanso
		${CMAKE_CURRENT_SOURCE_DIR}/${name}
		${KANSO_SOURCE_DIR}/kits/support
		${KANSO_SOURCE_DIR}/kits/app
		${KANSO_SOURCE_DIR}/kits/interface
		${KANSO_SOURCE_DIR}/kits/storage
		${KANSO_SOURCE_DIR}/kits/locale
		${KANSO_SOURCE_DIR}/kits/textencoding
		${KANSO_SOURCE_DIR}/kits/shared
		${KANSO_SOURCE_DIR}/kits/translation
		${KANSO_SOURCE_DIR}/kits/tracker
		${KANSO_SOURCE_DIR}/kits/network
		${KANSO_SOURCE_DIR}/kits/media
		${KANSO_SOURCE_DIR}/libs/libkanso
	)
	target_link_libraries(${name} PRIVATE ${TOOL_LIBS} kanso_be kanso)
	if(TOOL_RDEFS)
		kanso_add_resources(${name} ${TOOL_RDEFS})
	endif()
endfunction()

kanso_cli_tool(addattr)
kanso_cli_tool(catattr)
kanso_cli_tool(listattr)
kanso_cli_tool(rmattr)
kanso_cli_tool(copyattr)
kanso_cli_tool(mvattr)

kanso_cli_tool(setmime RDEFS setmime/setmime.rdef)
kanso_cli_tool(settype)
kanso_cli_tool(setversion)
kanso_cli_tool(version)
kanso_cli_tool(listres)
kanso_cli_tool(xres)

kanso_cli_tool(query)
kanso_cli_tool(lsindex)
kanso_cli_tool(mkindex)
kanso_cli_tool(rmindex)
kanso_cli_tool(reindex)

kanso_cli_tool(hey RDEFS hey/hey.rdef)
kanso_cli_tool(roster)
kanso_cli_tool(open LIBS kanso_bnetapi)
kanso_cli_tool(quit)
kanso_cli_tool(waitfor LIBS kanso_bnetapi)
kanso_cli_tool(message)
kanso_cli_tool(spybmessage)

kanso_cli_tool(desklink
	RDEFS desklink/desklink.rdef desklink/SpeakerBox.rdef)
# Media kit is a static archive, not part of libbe. Link the archive
# file so its public interface kit is not pulled in beside libbe.
if(TARGET kanso_media)
	target_link_libraries(desklink PRIVATE
		$<TARGET_FILE:kanso_media>
		kanso_media_plugin)
	add_dependencies(desklink kanso_media kanso_media_plugin)
endif()
kanso_cli_tool(alert)
kanso_cli_tool(notify LIBS kanso_translation_so RDEFS notify/notify.rdef)
kanso_cli_tool(clipboard)
kanso_cli_tool(filepanel LIBS kanso_tracker_so)
kanso_cli_tool(trash)
kanso_cli_tool(draggers)
kanso_cli_tool(setdecor)
kanso_cli_tool(setcontrollook)
kanso_cli_tool(screeninfo)
kanso_cli_tool(listfont)
kanso_cli_tool(modifiers)
kanso_cli_tool(translate LIBS kanso_translation_so)
kanso_cli_tool(urlwrapper RDEFS urlwrapper/urlwrapper.rdef)
kanso_cli_tool(finddir)
kanso_cli_tool(findpaths)
kanso_cli_tool(isvolume)

kanso_cli_tool(shutdown)
# Quick shutdown asks pid 1 with the registrar's init control client.
target_sources(shutdown PRIVATE
	${KANSO_SOURCE_DIR}/servers/registrar/InitControl.cpp)
target_include_directories(shutdown PRIVATE
	${KANSO_SOURCE_DIR}/servers/registrar)
kanso_cli_tool(sysinfo)

if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_test(NAME BIN_AttrRoundTrip
		COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/attr_roundtrip.sh"
			"${KANSO_BIN_DIR}")
	add_test(NAME BIN_SetType
		COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/settype_resources.sh"
			"${KANSO_BIN_DIR}")
	add_test(NAME BIN_QueryIndex
		COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/query_index.sh"
			"${KANSO_BIN_DIR}")
	add_test(NAME BIN_Desktop
		COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/desktop.sh"
			"${KANSO_BIN_DIR}")
	add_test(NAME BIN_System
		COMMAND /bin/bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/system.sh"
			"${KANSO_BIN_DIR}")
	set_tests_properties(BIN_AttrRoundTrip BIN_SetType BIN_QueryIndex
		BIN_Desktop BIN_System PROPERTIES TIMEOUT 60)
endif()

if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING
		AND TARGET GTest::gtest_main AND TARGET kanso_registrar_bin
		AND TARGET kanso-rc)
	find_package(Threads REQUIRED)

	add_executable(bin_script_app tests/BinScriptApp.cpp)
	target_compile_definitions(bin_script_app PRIVATE
		APP_SIGNATURE="application/x-vnd.kanso-bin-script")
	target_include_directories(bin_script_app PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/kits/app
		${KANSO_SOURCE_DIR}/kits/support
		${KANSO_SOURCE_DIR}/kits/storage)
	target_link_libraries(bin_script_app PRIVATE kanso_be kanso)
	kanso_program(bin_script_app)
	kanso_add_resources(bin_script_app tests/bin_script_app.rdef)

	add_executable(bin_script_tests tests/BinScriptTest.cpp)
	add_dependencies(bin_script_tests
		kanso_registrar_bin bin_script_app hey roster open quit message settype)
	target_compile_features(bin_script_tests PRIVATE cxx_std_17)
	target_compile_options(bin_script_tests PRIVATE -Wno-multichar)
	target_compile_definitions(bin_script_tests PRIVATE
		BIN_DIR="${KANSO_BIN_DIR}"
		BIN_SCRIPT_APP="$<TARGET_FILE:bin_script_app>"
		ROSTER_REGISTRAR="$<TARGET_FILE:kanso_registrar_bin>")
	target_include_directories(bin_script_tests PRIVATE
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/kits/app
		${KANSO_SOURCE_DIR}/kits/support
		${KANSO_SOURCE_DIR}/kits/storage)
	target_link_libraries(bin_script_tests PRIVATE
		kanso_be kanso GTest::gtest_main Threads::Threads)
	include(GoogleTest)
	gtest_discover_tests(bin_script_tests
		DISCOVERY_MODE PRE_TEST
		PROPERTIES RESOURCE_LOCK roster_registrar TIMEOUT 120)
endif()
