# Pack rules for a KPac. Does not change kanso_port_program or
# kanso_finish_ported_apps.
#
# A cross build compiles kpac for the guest. Running that binary on the
# host is the failure -DKANSO_RC already avoids. Native builds run
# $<TARGET_FILE:kpac>. -DKANSO_KPAC is a host binary. With neither, the
# pack target's command is cmake -E true.

# cmake_parse_arguments swallows an unknown keyword into the preceding
# list. An all-caps list item is that typo. DEPENDS values are target
# names, so they are not checked.
function(_kanso_kpac_parse prefix one multi)
	cmake_parse_arguments(${prefix} "" "${one}" "${multi}" ${ARGN})
	if(${prefix}_UNPARSED_ARGUMENTS)
		message(FATAL_ERROR
			"kanso package: unknown arguments: ${${prefix}_UNPARSED_ARGUMENTS}")
	endif()
	if(${prefix}_KEYWORDS_MISSING_VALUES)
		message(FATAL_ERROR
			"kanso package: missing value for ${${prefix}_KEYWORDS_MISSING_VALUES}")
	endif()
	foreach(key IN LISTS multi)
		if(key STREQUAL "DEPENDS")
			continue()
		endif()
		foreach(item IN LISTS ${prefix}_${key})
			if(item MATCHES "^[A-Z][A-Z0-9_]*$")
				message(FATAL_ERROR
					"kanso package: unknown argument ${item}")
			endif()
		endforeach()
	endforeach()
	foreach(key IN LISTS one multi)
		if(DEFINED ${prefix}_${key})
			set(${prefix}_${key} "${${prefix}_${key}}" PARENT_SCOPE)
		else()
			unset(${prefix}_${key} PARENT_SCOPE)
		endif()
	endforeach()
endfunction()

function(kanso_package)
	_kanso_kpac_parse(PKG
		"NAME;VERSION;SUMMARY;ARCHITECTURE;NET"
		"PROVIDES;REQUIRES;CONFLICTS;REPLACES;SUPPLEMENTS"
		${ARGN})
	if(NOT DEFINED PKG_NAME OR PKG_NAME STREQUAL ""
			OR NOT DEFINED PKG_VERSION OR PKG_VERSION STREQUAL ""
			OR NOT DEFINED PKG_SUMMARY OR PKG_SUMMARY STREQUAL "")
		message(FATAL_ERROR
			"kanso_package: NAME, VERSION, and SUMMARY are required")
	endif()
	if(PKG_NAME STREQUAL "system" OR PKG_NAME STREQUAL "kanso_base")
		message(FATAL_ERROR
			"kanso_package: NAME must not be system or kanso_base")
	endif()
	if(PKG_NAME MATCHES "[\n\r\t]" OR PKG_VERSION MATCHES "[\n\r\t]"
			OR PKG_SUMMARY MATCHES "[\n\r\t]")
		message(FATAL_ERROR
			"kanso_package(${PKG_NAME}): name, version, and summary must be one line")
	endif()
	if(NOT DEFINED PKG_ARCHITECTURE OR PKG_ARCHITECTURE STREQUAL "")
		set(PKG_ARCHITECTURE "x86_64")
	endif()
	if(NOT PKG_ARCHITECTURE STREQUAL "x86_64")
		message(FATAL_ERROR
			"kanso_package(${PKG_NAME}): architecture must be x86_64")
	endif()

	set(self "${PKG_NAME} = ${PKG_VERSION}")
	set(has_self FALSE)
	foreach(item IN LISTS PKG_PROVIDES)
		if(item STREQUAL "${self}")
			set(has_self TRUE)
		endif()
	endforeach()
	if(NOT has_self)
		message(FATAL_ERROR
			"kanso_package(${PKG_NAME}): PROVIDES must include \"${self}\"")
	endif()
	# Not inserted when absent. The caller writes the base requirement.
	set(base_req "kanso_base >= 2026.4")
	set(has_req FALSE)
	foreach(item IN LISTS PKG_REQUIRES)
		if(item STREQUAL "${base_req}")
			set(has_req TRUE)
		endif()
	endforeach()
	if(NOT has_req)
		message(FATAL_ERROR
			"kanso_package(${PKG_NAME}): REQUIRES must include \"${base_req}\"")
	endif()

	set(meta "${CMAKE_BINARY_DIR}/kpac/${PKG_NAME}-${PKG_VERSION}-${PKG_ARCHITECTURE}.kpacmeta")
	file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/kpac")
	set(body "")
	string(APPEND body "name ${PKG_NAME}\n")
	string(APPEND body "version ${PKG_VERSION}\n")
	string(APPEND body "architecture ${PKG_ARCHITECTURE}\n")
	string(APPEND body "summary ${PKG_SUMMARY}\n")
	foreach(kind provides requires conflicts replaces supplements)
		string(TOUPPER "${kind}" kind_upper)
		foreach(item IN LISTS "PKG_${kind_upper}")
			if(item STREQUAL "")
				continue()
			endif()
			if(item MATCHES "[\n\r\t]")
				message(FATAL_ERROR
					"kanso_package(${PKG_NAME}): ${kind} item must be one line")
			endif()
			string(APPEND body "${kind} ${item}\n")
		endforeach()
	endforeach()
	if(DEFINED PKG_NET AND NOT PKG_NET STREQUAL "")
		if(NOT PKG_NET STREQUAL "yes" AND NOT PKG_NET STREQUAL "no")
			message(FATAL_ERROR
				"kanso_package(${PKG_NAME}): NET must be yes or no")
		endif()
		string(APPEND body "net ${PKG_NET}\n")
	endif()
	# Configure time. file(GENERATE) would run too late for kanso_applet's APPEND.
	file(WRITE "${meta}" "${body}")

	set_property(GLOBAL PROPERTY "KANSO_PACKAGE_DEFINED_${PKG_NAME}" ON)
	set_property(GLOBAL PROPERTY "KANSO_PACKAGE_VERSION_${PKG_NAME}" "${PKG_VERSION}")
	set_property(GLOBAL PROPERTY "KANSO_PACKAGE_ARCH_${PKG_NAME}" "${PKG_ARCHITECTURE}")
	set_property(GLOBAL PROPERTY "KANSO_PACKAGE_META_${PKG_NAME}" "${meta}")
	set_property(GLOBAL PROPERTY "KANSO_PACKAGE_TARGETS_${PKG_NAME}" "")
endfunction()

function(kanso_package_file)
	_kanso_kpac_parse(ARG "PACKAGE;TARGET;KIND;DESTINATION" "" ${ARGN})
	if(NOT DEFINED ARG_PACKAGE OR ARG_PACKAGE STREQUAL ""
			OR NOT DEFINED ARG_TARGET OR ARG_TARGET STREQUAL ""
			OR NOT DEFINED ARG_KIND OR ARG_KIND STREQUAL ""
			OR NOT DEFINED ARG_DESTINATION OR ARG_DESTINATION STREQUAL "")
		message(FATAL_ERROR
			"kanso_package_file: PACKAGE, TARGET, KIND, and DESTINATION are required")
	endif()
	get_property(defined GLOBAL PROPERTY "KANSO_PACKAGE_DEFINED_${ARG_PACKAGE}")
	if(NOT defined)
		message(FATAL_ERROR
			"kanso_package_file: package ${ARG_PACKAGE} was not declared")
	endif()
	if(ARG_KIND STREQUAL "RUNTIME")
		install(TARGETS ${ARG_TARGET} RUNTIME DESTINATION ${ARG_DESTINATION}
			COMPONENT "kpac-${ARG_PACKAGE}" EXCLUDE_FROM_ALL)
	elseif(ARG_KIND STREQUAL "LIBRARY")
		install(TARGETS ${ARG_TARGET} LIBRARY DESTINATION ${ARG_DESTINATION}
			COMPONENT "kpac-${ARG_PACKAGE}" EXCLUDE_FROM_ALL)
	else()
		message(FATAL_ERROR
			"kanso_package_file(${ARG_PACKAGE}): KIND must be RUNTIME or LIBRARY")
	endif()
	set_property(GLOBAL APPEND PROPERTY "KANSO_PACKAGE_TARGETS_${ARG_PACKAGE}"
		"${ARG_TARGET}")
endfunction()

function(kanso_package_symlink)
	_kanso_kpac_parse(ARG "PACKAGE;LINK;TARGET" "" ${ARGN})
	if(NOT DEFINED ARG_PACKAGE OR ARG_PACKAGE STREQUAL ""
			OR NOT DEFINED ARG_LINK OR ARG_LINK STREQUAL ""
			OR NOT DEFINED ARG_TARGET OR ARG_TARGET STREQUAL "")
		message(FATAL_ERROR
			"kanso_package_symlink: PACKAGE, LINK, and TARGET are required")
	endif()
	get_property(defined GLOBAL PROPERTY "KANSO_PACKAGE_DEFINED_${ARG_PACKAGE}")
	if(NOT defined)
		message(FATAL_ERROR
			"kanso_package_symlink: package ${ARG_PACKAGE} was not declared")
	endif()
	# CREATE_LINK does not make parents. The stage walk needs the directory
	# that holds LINK, and the link has to stay under the install prefix.
	get_filename_component(link_dir "${ARG_LINK}" DIRECTORY)
	# A package name may contain '-'. A CMake function name may not.
	string(MAKE_C_IDENTIFIER "_kanso_kpac_symlink_${ARG_PACKAGE}" link_fn)
	# return() has to leave this function, not cmake_install.cmake, or a
	# full install would skip every rule after the first symlink.
	install(CODE
"function(${link_fn})
	if(NOT \"\${CMAKE_INSTALL_COMPONENT}\" STREQUAL \"kpac-${ARG_PACKAGE}\")
		return()
	endif()
	file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${link_dir}\")
	file(CREATE_LINK \"${ARG_TARGET}\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${ARG_LINK}\" SYMBOLIC)
endfunction()
${link_fn}()
"
		COMPONENT "kpac-${ARG_PACKAGE}" EXCLUDE_FROM_ALL)
endfunction()

function(kanso_applet)
	_kanso_kpac_parse(ARG "PACKAGE;SECTION;MENU_NAME;EXEC" "" ${ARGN})
	if(NOT DEFINED ARG_PACKAGE OR ARG_PACKAGE STREQUAL ""
			OR NOT DEFINED ARG_SECTION OR ARG_SECTION STREQUAL ""
			OR NOT DEFINED ARG_MENU_NAME OR ARG_MENU_NAME STREQUAL ""
			OR NOT DEFINED ARG_EXEC OR ARG_EXEC STREQUAL "")
		message(FATAL_ERROR
			"kanso_applet: PACKAGE, SECTION, MENU_NAME, and EXEC are required")
	endif()
	set(sections "Internet & Networking" "Graphics & Media"
		"Productivity" "Development" "Games" "Utilities" "System"
		"Preferences" "Desktop applets" "Demos")
	if(NOT ARG_SECTION IN_LIST sections)
		message(FATAL_ERROR
			"kanso_applet(${ARG_PACKAGE}): section must be one of: ${sections}")
	endif()
	if(ARG_MENU_NAME MATCHES "[\t\r\n]")
		message(FATAL_ERROR
			"kanso_applet(${ARG_PACKAGE}): MENU_NAME must be one line")
	endif()
	if(ARG_EXEC MATCHES "[\t\r\n]" OR NOT ARG_EXEC MATCHES "^/")
		message(FATAL_ERROR
			"kanso_applet(${ARG_PACKAGE}): EXEC must be an absolute path")
	endif()
	get_property(meta GLOBAL PROPERTY "KANSO_PACKAGE_META_${ARG_PACKAGE}")
	if(NOT meta)
		message(FATAL_ERROR
			"kanso_applet: package ${ARG_PACKAGE} was not declared")
	endif()
	file(APPEND "${meta}"
		"applet\t${ARG_SECTION}\t${ARG_MENU_NAME}\t${ARG_EXEC}\n")
endfunction()

function(kanso_package_build)
	_kanso_kpac_parse(ARG "PACKAGE;STAGE;RSRC;RSRC_MEMBER" "DEPENDS" ${ARGN})
	if(NOT DEFINED ARG_PACKAGE OR ARG_PACKAGE STREQUAL "")
		message(FATAL_ERROR "kanso_package_build: PACKAGE is required")
	endif()
	set(have_rsrc FALSE)
	if(DEFINED ARG_RSRC AND NOT ARG_RSRC STREQUAL "")
		set(have_rsrc TRUE)
	endif()
	set(have_member FALSE)
	if(DEFINED ARG_RSRC_MEMBER AND NOT ARG_RSRC_MEMBER STREQUAL "")
		set(have_member TRUE)
	endif()
	if(have_rsrc AND NOT have_member)
		message(FATAL_ERROR
			"kanso_package_build(${ARG_PACKAGE}): RSRC_MEMBER is required with RSRC")
	endif()
	if(have_member AND NOT have_rsrc)
		message(FATAL_ERROR
			"kanso_package_build(${ARG_PACKAGE}): RSRC is required with RSRC_MEMBER")
	endif()
	get_property(defined GLOBAL PROPERTY "KANSO_PACKAGE_DEFINED_${ARG_PACKAGE}")
	if(NOT defined)
		message(FATAL_ERROR
			"kanso_package_build: package ${ARG_PACKAGE} was not declared")
	endif()
	get_property(version GLOBAL PROPERTY "KANSO_PACKAGE_VERSION_${ARG_PACKAGE}")
	get_property(arch GLOBAL PROPERTY "KANSO_PACKAGE_ARCH_${ARG_PACKAGE}")
	get_property(meta GLOBAL PROPERTY "KANSO_PACKAGE_META_${ARG_PACKAGE}")
	get_property(file_targets GLOBAL PROPERTY "KANSO_PACKAGE_TARGETS_${ARG_PACKAGE}")

	if(DEFINED ARG_STAGE AND NOT ARG_STAGE STREQUAL "")
		set(stage "${ARG_STAGE}")
		set(have_stage TRUE)
	else()
		set(stage "${CMAKE_BINARY_DIR}/kpac-stage/${ARG_PACKAGE}-${version}")
		set(have_stage FALSE)
	endif()
	set(output "${CMAKE_BINARY_DIR}/kpac/${ARG_PACKAGE}-${version}-${arch}.kpac")
	set(meta_build "${CMAKE_BINARY_DIR}/kpac/${ARG_PACKAGE}-${version}-${arch}.kpacmeta.build")

	set(deps)
	foreach(dep IN LISTS file_targets ARG_DEPENDS)
		if(NOT dep STREQUAL "")
			list(APPEND deps "${dep}")
		endif()
	endforeach()

	# Same split as KANSO_RC: a set cache path wins, else the host
	# binary this build produces, else do not run the guest kpac.
	if(KANSO_KPAC)
		set(kpac_bin "${KANSO_KPAC}")
	elseif(CMAKE_CROSSCOMPILING)
		if(deps)
			list(REMOVE_DUPLICATES deps)
			set(deps_arg DEPENDS ${deps})
		else()
			set(deps_arg)
		endif()
		# Custom targets are not in the default all target unless ALL is
		# passed. EXCLUDE_FROM_ALL is not an add_custom_target keyword on
		# this CMake; passing it becomes a command or a byproduct.
		add_custom_target("kpac-${ARG_PACKAGE}"
			COMMAND ${CMAKE_COMMAND} -E true
			${deps_arg}
			VERBATIM
			COMMENT "kpac ${ARG_PACKAGE} not packed (cross build, no KANSO_KPAC)")
		set_property(TARGET "kpac-${ARG_PACKAGE}" PROPERTY EXCLUDE_FROM_ALL TRUE)
		_kanso_kpac_group("${ARG_PACKAGE}")
		return()
	else()
		set(kpac_bin "$<TARGET_FILE:kpac>")
		# App directories are configured before src/kanso/tools/kpac.
		# Deferred arguments expand later, so bake the target name in now.
		if(TARGET kpac)
			list(APPEND deps kpac)
		else()
			set(pkg_target "kpac-${ARG_PACKAGE}")
			cmake_language(EVAL CODE "
				cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]]
					CALL add_dependencies [[${pkg_target}]] kpac)
			")
		endif()
	endif()

	if(deps)
		list(REMOVE_DUPLICATES deps)
		set(deps_arg DEPENDS ${deps})
	else()
		set(deps_arg)
	endif()

	set(stage_cmds)
	if(NOT have_stage)
		set(stage_cmds
			COMMAND ${CMAKE_COMMAND} -E rm -rf -- "${stage}"
			COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}"
			COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}"
				--component "kpac-${ARG_PACKAGE}"
				--prefix "${stage}")
	endif()
	set(rsrc_cmd)
	if(have_rsrc)
		# Append rsrc-attrs stdout onto the metadata copy. CMake does not
		# write the container; kpac create does.
		set(rsrc_cmd
			COMMAND /bin/sh -c
				"\"$1\" rsrc-attrs --rsrc \"$2\" --member \"$3\" >> \"$4\""
				sh
				"${kpac_bin}"
				"${ARG_RSRC}"
				"${ARG_RSRC_MEMBER}"
				"${meta_build}")
	endif()
	# A package records the folder and commit it is built from: an App Store
	# app its <Category>/<app>, a program of this repository its src/kanso
	# folder. kpac-sign.sh refuses a package without them.
	set(origin_args)
	if(KANSO_APP_STORE_DIR)
		file(REAL_PATH "${KANSO_APP_STORE_DIR}" store_root)
		file(REAL_PATH "${CMAKE_CURRENT_SOURCE_DIR}" caller_dir)
		file(RELATIVE_PATH app_folder "${store_root}" "${caller_dir}")
		if(app_folder MATCHES "^([A-Za-z0-9_-]+/[^/]+)")
			set(origin_args --origin "${store_root}/${CMAKE_MATCH_1}")
		else()
			file(REAL_PATH "${CMAKE_SOURCE_DIR}/src/kanso" os_root)
			string(FIND "${caller_dir}/" "${os_root}/" os_at)
			if(os_at EQUAL 0 AND NOT caller_dir STREQUAL os_root)
				set(origin_args --origin "${caller_dir}")
			endif()
		endif()
	endif()
	# Not part of the default all target. See the cross-build branch.
	add_custom_target("kpac-${ARG_PACKAGE}"
		${stage_cmds}
		COMMAND ${CMAKE_COMMAND} -E copy "${meta}" "${meta_build}"
		${rsrc_cmd}
		# After the stage exists. Reads DT_NEEDED and appends provides.
		# A missing base-provides fails this command, not configure.
		COMMAND /bin/sh "${KANSO_APP_STORE_DIR}/App-Store-Scripts-Tools-Packager/kpac-deps.sh"
			--stage "${stage}"
			--append "${meta_build}"
			${origin_args}
		COMMAND "${kpac_bin}" create
			--stage "${stage}"
			--meta "${meta_build}"
			--output "${output}"
		${deps_arg}
		BYPRODUCTS "${output}"
		VERBATIM
		COMMENT "kpac create ${ARG_PACKAGE}")
	set_property(TARGET "kpac-${ARG_PACKAGE}" PROPERTY EXCLUDE_FROM_ALL TRUE)
	_kanso_kpac_group("${ARG_PACKAGE}")
endfunction()

# One target that packs every application. Not part of the default build.
function(_kanso_kpac_group name)
	if(NOT TARGET kpac-apps)
		add_custom_target(kpac-apps
			COMMENT "Pack every Kanso application")
	endif()
	add_dependencies(kpac-apps "kpac-${name}")
endfunction()

# The Deskbar menu section for a category word.
function(_kanso_deskbar_section cat binary out)
	if(cat STREQUAL "internet")
		set(section "Internet & Networking")
	elseif(cat STREQUAL "media")
		set(section "Graphics & Media")
	elseif(cat STREQUAL "productivity")
		set(section "Productivity")
	elseif(cat STREQUAL "development")
		set(section "Development")
	elseif(cat STREQUAL "games")
		set(section "Games")
	elseif(cat STREQUAL "utilities")
		set(section "Utilities")
	elseif(cat STREQUAL "system")
		set(section "System")
	elseif(cat STREQUAL "applets")
		set(section "Desktop applets")
	elseif(cat STREQUAL "preferences")
		set(section "Preferences")
	elseif(cat STREQUAL "demos")
		set(section "Demos")
	else()
		message(FATAL_ERROR
			"kanso package: unknown deskbar category '${cat}' for ${binary}")
	endif()
	set("${out}" "${section}" PARENT_SCOPE)
endfunction()

# Deskbar category file: category, binary, then the menu name.
# section is empty when the binary is not listed. skip is TRUE for skip and hidden.
function(_kanso_deskbar_lookup binary out_section out_menu out_skip)
	set(section "")
	set(menu "")
	set(skip FALSE)
	set(path "${CMAKE_SOURCE_DIR}/src/kanso/data/deskbar/categories")
	if(EXISTS "${path}")
		file(STRINGS "${path}" lines)
		foreach(line IN LISTS lines)
			string(STRIP "${line}" line)
			if(line STREQUAL "" OR line MATCHES "^#")
				continue()
			endif()
			string(REGEX REPLACE "[ \t]+" ";" parts "${line}")
			list(LENGTH parts nparts)
			if(nparts LESS 2)
				continue()
			endif()
			list(GET parts 0 cat)
			list(GET parts 1 bin)
			if(NOT bin STREQUAL "${binary}")
				continue()
			endif()
			if(nparts GREATER 2)
				list(SUBLIST parts 2 -1 menu_parts)
				list(JOIN menu_parts " " menu)
			else()
				set(menu "${bin}")
			endif()
			# A hidden program is part of the system, not an app of its own.
			if(cat STREQUAL "skip" OR cat STREQUAL "hidden")
				set(skip TRUE)
			else()
				_kanso_deskbar_section("${cat}" "${binary}" section)
			endif()
			break()
		endforeach()
	endif()
	set("${out_section}" "${section}" PARENT_SCOPE)
	set("${out_menu}" "${menu}" PARENT_SCOPE)
	set("${out_skip}" "${skip}" PARENT_SCOPE)
endfunction()

# Package one kanso_port_program. The binary, its module, the Deskbar
# symlink, and the applet row. NET defaults to no. SECTION (a category word
# from src/kanso/data/deskbar/categories) and MENU come from the app; without
# SECTION the program is looked up in that file. SECTION none packages a
# command-line tool: it gets no Deskbar symlink and no applet row.
function(kanso_package_program target)
	_kanso_kpac_parse(ARG "OUTPUT;NET;SUMMARY;NAME;VERSION;RSRC;SECTION;MENU" "DATA;REQUIRES" ${ARGN})
	if(NOT DEFINED ARG_OUTPUT OR ARG_OUTPUT STREQUAL "")
		set(ARG_OUTPUT "${target}")
	endif()
	if(ARG_SECTION STREQUAL "none")
		set(section "none")
		set(menu "")
	elseif(ARG_SECTION)
		_kanso_deskbar_section("${ARG_SECTION}" "${ARG_OUTPUT}" section)
		set(menu "${ARG_MENU}")
	else()
		_kanso_deskbar_lookup("${ARG_OUTPUT}" section menu skip)
		if(skip)
			return()
		endif()
	endif()
	if(section STREQUAL "")
		message(FATAL_ERROR
			"kanso_package_program(${ARG_OUTPUT}): give it a PACKAGE_SECTION, "
			"or add it to src/kanso/data/deskbar/categories")
	endif()
	if(menu STREQUAL "")
		set(menu "${ARG_OUTPUT}")
	endif()
	# A tab would split the applet record. A space is a real Deskbar name.
	if(menu MATCHES "[\t]")
		set(menu "${target}")
	endif()
	if(NOT DEFINED ARG_NAME OR ARG_NAME STREQUAL "")
		string(TOLOWER "${target}" ARG_NAME)
	endif()
	if(NOT DEFINED ARG_VERSION OR ARG_VERSION STREQUAL "")
		set(ARG_VERSION "1.0.0")
	endif()
	# A release raises every package's version, or installed systems would
	# not take the new build: -DKANSO_PACKAGE_REVISION=1 makes 1.0.0 1.0.0.1.
	if(NOT "${KANSO_PACKAGE_REVISION}" STREQUAL "")
		string(APPEND ARG_VERSION ".${KANSO_PACKAGE_REVISION}")
	endif()
	if(NOT DEFINED ARG_SUMMARY OR ARG_SUMMARY STREQUAL "")
		set(ARG_SUMMARY "${menu}")
	endif()
	if(NOT DEFINED ARG_NET OR ARG_NET STREQUAL "")
		set(ARG_NET "no")
	endif()
	if(section STREQUAL "Preferences")
		set(link_top "preferences")
	elseif(section STREQUAL "Demos")
		set(link_top "demos")
	else()
		set(link_top "apps")
	endif()
	kanso_package(
		NAME "${ARG_NAME}"
		VERSION "${ARG_VERSION}"
		SUMMARY "${ARG_SUMMARY}"
		NET "${ARG_NET}"
		PROVIDES "${ARG_NAME} = ${ARG_VERSION}"
		REQUIRES "kanso_base >= 2026.4" ${ARG_REQUIRES})
	kanso_package_file(PACKAGE "${ARG_NAME}" TARGET "kanso_bin_${target}"
		KIND RUNTIME DESTINATION usr/bin)
	kanso_package_file(PACKAGE "${ARG_NAME}" TARGET "${target}"
		KIND LIBRARY DESTINATION usr/lib/kanso/apps)
	foreach(item IN LISTS ARG_DATA)
		set(path "${CMAKE_CURRENT_SOURCE_DIR}/${item}")
		if(IS_DIRECTORY "${path}")
			install(DIRECTORY "${path}"
				DESTINATION "usr/share/kanso/${ARG_OUTPUT}"
				COMPONENT "kpac-${ARG_NAME}" EXCLUDE_FROM_ALL)
		elseif(EXISTS "${path}")
			install(FILES "${path}"
				DESTINATION "usr/share/kanso/${ARG_OUTPUT}"
				COMPONENT "kpac-${ARG_NAME}" EXCLUDE_FROM_ALL)
		else()
			message(FATAL_ERROR
				"kanso_port_program(${target}): PACKAGE_DATA names ${item}, "
				"which is not in ${CMAKE_CURRENT_SOURCE_DIR}")
		endif()
	endforeach()
	if(NOT section STREQUAL "none")
		kanso_package_symlink(PACKAGE "${ARG_NAME}"
			LINK "usr/share/kanso/${link_top}/${menu}"
			TARGET "../../../bin/${ARG_OUTPUT}")
		kanso_applet(PACKAGE "${ARG_NAME}"
			SECTION "${section}"
			MENU_NAME "${menu}"
			EXEC "/usr/bin/${ARG_OUTPUT}")
	endif()
	if(DEFINED ARG_RSRC AND NOT ARG_RSRC STREQUAL "")
		kanso_package_build(PACKAGE "${ARG_NAME}"
			RSRC "${ARG_RSRC}"
			RSRC_MEMBER "usr/bin/${ARG_OUTPUT}")
	else()
		kanso_package_build(PACKAGE "${ARG_NAME}")
	endif()
endfunction()
