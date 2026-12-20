# kanso_add_resources(<target> <rdef>...)
#
# Compile the .rdef files with the host kanso-rc and attach the resource
# file as a non-allocated .kanso.rsrc section after the target links.
# Called from the directory that created the target: add_custom_command(TARGET)
# is only legal there.

function(kanso_add_resources target)
	if(NOT TARGET ${target})
		message(FATAL_ERROR "kanso_add_resources: no target '${target}'")
	endif()
	if(ARGC LESS 2)
		message(FATAL_ERROR "kanso_add_resources: ${target} has no rdef files")
	endif()
	get_property(already TARGET ${target} PROPERTY KANSO_RSRC_ATTACHED)
	if(already)
		message(FATAL_ERROR
			"kanso_add_resources: ${target} already has resources")
	endif()

	if(NOT CMAKE_OBJCOPY)
		message(FATAL_ERROR
			"CMAKE_OBJCOPY is not set; cannot add the .kanso.rsrc section.")
	endif()

	if(KANSO_RC)
		set(rc_tool "${KANSO_RC}")
	elseif(CMAKE_CROSSCOMPILING)
		message(FATAL_ERROR
			"This is a cross build and -DKANSO_RC is not set. "
			"Pass the host kanso-rc binary "
			"(-DKANSO_RC=$(HOST_DIR)/bin/kanso-rc, or the "
			"build-host-tools/kanso-rc path scripts/kanso-dev.sh uses).")
	else()
		# The executable is created later in the top-level list. The
		# generator expression becomes a build edge once that target exists.
		set(rc_tool "$<TARGET_FILE:kanso-rc>")
	endif()

	set(rdefs)
	set(includes)
	foreach(rdef IN LISTS ARGN)
		if(NOT IS_ABSOLUTE "${rdef}")
			set(rdef "${CMAKE_CURRENT_SOURCE_DIR}/${rdef}")
		endif()
		if(NOT EXISTS "${rdef}")
			message(FATAL_ERROR "kanso_add_resources: missing ${rdef}")
		endif()
		list(APPEND rdefs "${rdef}")
		get_filename_component(dir "${rdef}" DIRECTORY)
		list(APPEND includes "-I${dir}")
	endforeach()
	list(REMOVE_DUPLICATES includes)
	set_property(TARGET ${target} PROPERTY KANSO_RDEFS "${rdefs}")
	set_property(TARGET ${target} PROPERTY KANSO_RSRC_ATTACHED ON)

	set(rsrc "${CMAKE_BINARY_DIR}/rsrc/${target}.rsrc")
	file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/rsrc")

	set(rc_depends ${rdefs})
	# Files an rdef imports (icons, PNGs) are inputs too. Without them a new
	# image leaves the old one in the binary until a clean build.
	foreach(rdef IN LISTS rdefs)
		set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${rdef}")
		get_filename_component(dir "${rdef}" DIRECTORY)
		file(STRINGS "${rdef}" imports REGEX "import[ \t]+\"[^\"]+\"")
		foreach(line IN LISTS imports)
			string(REGEX REPLACE ".*import[ \t]+\"([^\"]+)\".*" "\\1" name "${line}")
			if(NOT IS_ABSOLUTE "${name}")
				set(name "${dir}/${name}")
			endif()
			if(EXISTS "${name}")
				list(APPEND rc_depends "${name}")
			endif()
		endforeach()
	endforeach()
	if(TARGET kanso-rc)
		list(APPEND rc_depends kanso-rc)
	endif()

	add_custom_command(
		OUTPUT "${rsrc}"
		COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/cmake/kanso-rc-compile.sh"
			"${CMAKE_C_COMPILER}"
			"${rc_tool}"
			"${rsrc}"
			${includes}
			--
			${rdefs}
		DEPENDS ${rc_depends}
		VERBATIM
		COMMENT "kanso-rc ${target}"
	)
	add_custom_target(${target}_kanso_rsrc DEPENDS "${rsrc}")
	add_dependencies(${target} ${target}_kanso_rsrc)
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${rsrc}")
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND "${CMAKE_OBJCOPY}"
			--add-section ".kanso.rsrc=${rsrc}"
			--set-section-flags .kanso.rsrc=readonly,noload
			"$<TARGET_FILE:${target}>"
		VERBATIM
		COMMENT "objcopy .kanso.rsrc ${target}"
	)
	set_property(GLOBAL APPEND PROPERTY KANSO_RESOURCE_TARGETS "${target}")
endfunction()

# When kanso-rc is built in this tree, every recorded resource target has
# to wait for it. Cross builds pass -DKANSO_RC and have no such target.
function(kanso_attach_recorded_resources)
	if(NOT TARGET kanso-rc)
		return()
	endif()
	get_property(targets GLOBAL PROPERTY KANSO_RESOURCE_TARGETS)
	if(NOT targets)
		return()
	endif()
	list(REMOVE_DUPLICATES targets)
	foreach(target IN LISTS targets)
		if(TARGET ${target}_kanso_rsrc)
			add_dependencies(${target}_kanso_rsrc kanso-rc)
		endif()
	endforeach()
endfunction()
