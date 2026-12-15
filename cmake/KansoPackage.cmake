# Pack rules for a KPac. Does not change kanso_port_program or
# kanso_finish_ported_apps.
#
# A cross build compiles kpac for the guest. Running that binary on the
# host is the failure -DKANSO_RC already avoids. Native builds run
# $<TARGET_FILE:kpac>. -DKANSO_KPAC is a host binary. With neither, the
# pack target's command is cmake -E true.

# List keywords are greedy in cmake_parse_arguments, so a typo after
# PROVIDES becomes another resolvable. Walk the arguments instead.
# An all-caps token inside a list is an unknown keyword, not a record.
function(_kanso_kpac_parse prefix one_keys multi_keys)
	set(allowed ${one_keys} ${multi_keys})
	set(current "")
	set(is_multi FALSE)
	set(need FALSE)
	set(unparsed "")
	foreach(arg IN LISTS ARGN)
		if(arg IN_LIST allowed)
			if(need)
				message(FATAL_ERROR
					"kanso package: missing value for ${current}")
			endif()
			set(current "${arg}")
			if(current IN_LIST multi_keys)
				set(is_multi TRUE)
				set(need FALSE)
			else()
				set(is_multi FALSE)
				set(need TRUE)
			endif()
			continue()
		endif()
		if(current STREQUAL "")
			list(APPEND unparsed "${arg}")
			continue()
		endif()
		if(is_multi)
			# DEPENDS values are target names. Resolvable records are not
			# a single all-caps token; that shape is a misspelled keyword.
			if(NOT current STREQUAL "DEPENDS" AND arg MATCHES "^[A-Z][A-Z0-9_]*$")
				message(FATAL_ERROR
					"kanso package: unknown argument ${arg}")
			endif()
			list(APPEND "val_${current}" "${arg}")
		else()
			if(DEFINED "val_${current}")
				message(FATAL_ERROR
					"kanso package: ${current} given twice")
			endif()
			set("val_${current}" "${arg}")
			set(need FALSE)
			set(current "")
		endif()
	endforeach()
	if(need)
		message(FATAL_ERROR
			"kanso package: missing value for ${current}")
	endif()
	set("${prefix}_UNPARSED" "${unparsed}" PARENT_SCOPE)
	foreach(key IN LISTS allowed)
		if(DEFINED "val_${key}")
			set("${prefix}_${key}" "${val_${key}}" PARENT_SCOPE)
		else()
			unset("${prefix}_${key}" PARENT_SCOPE)
		endif()
	endforeach()
endfunction()

function(kanso_package)
	_kanso_kpac_parse(PKG
		"NAME;VERSION;SUMMARY;ARCHITECTURE"
		"PROVIDES;REQUIRES;CONFLICTS;REPLACES;SUPPLEMENTS"
		${ARGN})
	if(PKG_UNPARSED)
		message(FATAL_ERROR
			"kanso_package: unknown arguments: ${PKG_UNPARSED}")
	endif()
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
	if(ARG_UNPARSED)
		message(FATAL_ERROR
			"kanso_package_file: unknown arguments: ${ARG_UNPARSED}")
	endif()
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
			COMPONENT "kpac-${ARG_PACKAGE}")
	elseif(ARG_KIND STREQUAL "LIBRARY")
		install(TARGETS ${ARG_TARGET} LIBRARY DESTINATION ${ARG_DESTINATION}
			COMPONENT "kpac-${ARG_PACKAGE}")
	else()
		message(FATAL_ERROR
			"kanso_package_file(${ARG_PACKAGE}): KIND must be RUNTIME or LIBRARY")
	endif()
	set_property(GLOBAL APPEND PROPERTY "KANSO_PACKAGE_TARGETS_${ARG_PACKAGE}"
		"${ARG_TARGET}")
endfunction()

function(kanso_package_symlink)
	_kanso_kpac_parse(ARG "PACKAGE;LINK;TARGET" "" ${ARGN})
	if(ARG_UNPARSED)
		message(FATAL_ERROR
			"kanso_package_symlink: unknown arguments: ${ARG_UNPARSED}")
	endif()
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
	# return() has to leave this function, not cmake_install.cmake, or a
	# full install would skip every rule after the first symlink.
	install(CODE
"function(_kanso_kpac_symlink_${ARG_PACKAGE})
	if(NOT \"\${CMAKE_INSTALL_COMPONENT}\" STREQUAL \"kpac-${ARG_PACKAGE}\")
		return()
	endif()
	file(MAKE_DIRECTORY \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${link_dir}\")
	file(CREATE_LINK \"${ARG_TARGET}\" \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${ARG_LINK}\" SYMBOLIC)
endfunction()
_kanso_kpac_symlink_${ARG_PACKAGE}()
"
		COMPONENT "kpac-${ARG_PACKAGE}")
endfunction()

function(kanso_applet)
	_kanso_kpac_parse(ARG "PACKAGE;SECTION;MENU_NAME;EXEC" "" ${ARGN})
	if(ARG_UNPARSED)
		message(FATAL_ERROR
			"kanso_applet: unknown arguments: ${ARG_UNPARSED}")
	endif()
	if(NOT DEFINED ARG_PACKAGE OR ARG_PACKAGE STREQUAL ""
			OR NOT DEFINED ARG_SECTION OR ARG_SECTION STREQUAL ""
			OR NOT DEFINED ARG_MENU_NAME OR ARG_MENU_NAME STREQUAL ""
			OR NOT DEFINED ARG_EXEC OR ARG_EXEC STREQUAL "")
		message(FATAL_ERROR
			"kanso_applet: PACKAGE, SECTION, MENU_NAME, and EXEC are required")
	endif()
	set(sections "Applications" "Preferences" "Desktop applets" "Demos")
	if(NOT ARG_SECTION IN_LIST sections)
		message(FATAL_ERROR
			"kanso_applet(${ARG_PACKAGE}): section must be one of: ${sections}")
	endif()
	if(ARG_MENU_NAME MATCHES "[ \t\r\n]")
		message(FATAL_ERROR
			"kanso_applet(${ARG_PACKAGE}): MENU_NAME must be a single token")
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
	if(ARG_UNPARSED)
		message(FATAL_ERROR
			"kanso_package_build: unknown arguments: ${ARG_UNPARSED}")
	endif()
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
	# Not part of the default all target. See the cross-build branch.
	add_custom_target("kpac-${ARG_PACKAGE}"
		${stage_cmds}
		COMMAND ${CMAKE_COMMAND} -E copy "${meta}" "${meta_build}"
		${rsrc_cmd}
		COMMAND "${kpac_bin}" create
			--stage "${stage}"
			--meta "${meta_build}"
			--output "${output}"
		${deps_arg}
		BYPRODUCTS "${output}"
		VERBATIM
		COMMENT "kpac create ${ARG_PACKAGE}")
	set_property(TARGET "kpac-${ARG_PACKAGE}" PROPERTY EXCLUDE_FROM_ALL TRUE)
endfunction()
