# kanso_port_program(<target> [OUTPUT_NAME name] [LIBS ...] [RDEFS ...]
#                    [DEFINES ...] [EXCLUDE name...])
#
# Build a Kanso application or preference as three artifacts:
#   kanso_port_<target>   static archive for the link probe (main renamed)
#   <target>              shared module <Name>.so, the code load_add_on maps
#   kanso_bin_<target>    thin executable /usr/bin/<Name> that calls that main
# The executable keeps the .kanso.rsrc resources. The module is what glibc
# can dlopen; a PIE executable cannot. kanso_finish_ported_apps() links both
# after kanso_be exists. Called from the directory that owns the sources.

function(kanso_port_program target)
	# NO_PACKAGE skips the KPac. PACKAGE_NET is yes or no (default no).
	# PACKAGE_SUMMARY and PACKAGE_NAME override the Deskbar menu name
	# and the lowercased target name. PACKAGE_SECTION is the Deskbar
	# category word (internet, media, productivity, system, applets,
	# preferences, demos), or none for a command-line tool, which stays out
	# of the menu. PACKAGE_MENU is the name shown there.
	# PACKAGE_CATEGORY is the store category, the folder the app is in.
	# App-Store-Scripts-Tools-Packager/app-folder-check.py reads it. The build does not use it.
	# PACKAGE_DATA lists files and folders of the app's own folder that it
	# reads while it runs. They are installed, under their own names, in
	# /usr/share/kanso/<output name>/.
	# PACKAGE_REQUIRES lists other store packages it needs, each like
	# "searxng >= 2026.12.23". They are installed with it.
	cmake_parse_arguments(APP "NO_PACKAGE"
		"OUTPUT_NAME;PACKAGE_NET;PACKAGE_SUMMARY;PACKAGE_NAME;PACKAGE_VERSION;PACKAGE_SECTION;PACKAGE_MENU;PACKAGE_CATEGORY"
		"LIBS;RDEFS;DEFINES;EXCLUDE;PACKAGE_DATA;PACKAGE_REQUIRES" ${ARGN})
	if(APP_UNPARSED_ARGUMENTS)
		message(FATAL_ERROR
			"kanso_port_program(${target}): unknown arguments: ${APP_UNPARSED_ARGUMENTS}")
	endif()

	file(GLOB_RECURSE sources CONFIGURE_DEPENDS
		"${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/*.c")
	# A tests/ directory of this app, not a parent directory that happens
	# to be named tests. The replicant probe lives under image/tests/.
	set(kept)
	foreach(src IN LISTS sources)
		file(RELATIVE_PATH rel "${CMAKE_CURRENT_SOURCE_DIR}" "${src}")
		if(rel MATCHES "(^|/)tests/")
			continue()
		endif()
		list(APPEND kept "${src}")
	endforeach()
	set(sources "${kept}")
	foreach(ex IN LISTS APP_EXCLUDE)
		list(FILTER sources EXCLUDE REGEX "/${ex}$")
	endforeach()
	if(NOT sources)
		message(FATAL_ERROR "kanso_port_program(${target}): no sources")
	endif()

	string(MAKE_C_IDENTIFIER "kanso_skip_${target}" skip_main)
	set(archive "kanso_port_${target}")
	set(includes
		${KANSO_SOURCE_DIR}/libs/include/flat
		${CMAKE_CURRENT_SOURCE_DIR}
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

	add_library(${archive} STATIC ${sources})
	target_include_directories(${archive} PRIVATE ${includes})
	target_compile_definitions(${archive} PRIVATE
		"main=${skip_main}"
		${APP_DEFINES})
	kanso_configure_kit(${archive})
	if(KANSO_PORTS_EXCLUDE_FROM_ALL)
		set_target_properties(${archive} PROPERTIES EXCLUDE_FROM_ALL TRUE)
	endif()

	if(NOT KANSO_LINK_PROGRAMS)
		return()
	endif()

	if(APP_OUTPUT_NAME)
		set(oname "${APP_OUTPUT_NAME}")
	else()
		set(oname "${target}")
	endif()

	# The public target name stays <App>, so later CMakeLists that add
	# sources or libraries to the program attach them to the module.
	add_library(${target} SHARED ${sources})
	target_include_directories(${target} PRIVATE ${includes})
	if(APP_DEFINES)
		target_compile_definitions(${target} PRIVATE ${APP_DEFINES})
	endif()
	kanso_configure_kit(${target})
	set_target_properties(${target} PROPERTIES
		PREFIX ""
		OUTPUT_NAME "${oname}"
		SUFFIX ".so"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso/apps")
	set_property(TARGET ${target} PROPERTY KANSO_EXTRA_LIBS "${APP_LIBS}")
	set_property(TARGET ${target} PROPERTY KANSO_APP_OUTPUT "${oname}")
	set_property(TARGET ${target} PROPERTY KANSO_APP_EXE "kanso_bin_${target}")
	set_property(GLOBAL APPEND PROPERTY KANSO_PORTED_APPS "${target}")

	# One stub for every app. The module keeps the symbol main and also
	# exports it as kanso_app_main, so this C file can call it without
	# knowing the C++ signature. x86-64 ignores the unused argc/argv when
	# the app's main takes none.
	set(stub "${CMAKE_BINARY_DIR}/kanso_app_main_stub.c")
	if(NOT EXISTS "${stub}")
		file(WRITE "${stub}"
"extern int kanso_app_main(int argc, char **argv);
int main(int argc, char **argv)
{
	return kanso_app_main(argc, argv);
}
")
	endif()

	add_executable("kanso_bin_${target}" "${stub}")

	# A command-line tool carries no resources. That is how
	# scripts/kanso-deskbar-links.sh knows to keep it out of the menu.
	if(APP_PACKAGE_SECTION STREQUAL "none")
		set(APP_RDEFS)
	elseif(NOT APP_RDEFS)
		file(GLOB APP_RDEFS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.rdef")
	endif()
	if(APP_RDEFS)
		kanso_add_resources("kanso_bin_${target}" ${APP_RDEFS})
	endif()

	if(KANSO_PORTS_EXCLUDE_FROM_ALL)
		set_target_properties(${target} "kanso_bin_${target}"
			PROPERTIES EXCLUDE_FROM_ALL TRUE)
	endif()

	# The image still ships the program. This adds the store archive.
	# Deskbar's skip list, the store itself, and the probe stay unpackaged.
	if(APP_NO_PACKAGE OR target STREQUAL "repl_probe")
		return()
	endif()
	# A port the OS tree lists as a network client. An explicit
	# PACKAGE_NET argument still wins.
	if(NOT APP_PACKAGE_NET)
		get_property(_kanso_net_yes GLOBAL PROPERTY KANSO_PACKAGE_NET_YES)
		if(target IN_LIST _kanso_net_yes)
			set(APP_PACKAGE_NET yes)
		endif()
	endif()
	set(pack_args OUTPUT "${oname}")
	if(APP_PACKAGE_NET)
		list(APPEND pack_args NET "${APP_PACKAGE_NET}")
	endif()
	if(APP_PACKAGE_SUMMARY)
		list(APPEND pack_args SUMMARY "${APP_PACKAGE_SUMMARY}")
	endif()
	if(APP_PACKAGE_NAME)
		list(APPEND pack_args NAME "${APP_PACKAGE_NAME}")
	endif()
	if(APP_PACKAGE_VERSION)
		list(APPEND pack_args VERSION "${APP_PACKAGE_VERSION}")
	endif()
	if(APP_PACKAGE_SECTION)
		list(APPEND pack_args SECTION "${APP_PACKAGE_SECTION}")
	endif()
	if(APP_PACKAGE_MENU)
		list(APPEND pack_args MENU "${APP_PACKAGE_MENU}")
	endif()
	if(APP_RDEFS)
		list(APPEND pack_args RSRC
			"${CMAKE_BINARY_DIR}/rsrc/kanso_bin_${target}.rsrc")
	endif()
	if(APP_PACKAGE_DATA)
		list(APPEND pack_args DATA ${APP_PACKAGE_DATA})
	endif()
	if(APP_PACKAGE_REQUIRES)
		list(APPEND pack_args REQUIRES ${APP_PACKAGE_REQUIRES})
	endif()
	kanso_package_program("${target}" ${pack_args})
endfunction()

# An input_server add-on. The server dlopens a module whose path contains
# input_server/<kind> and calls instantiate_input_*. KIND is one or more of
# devices, filters, and methods. The same module is copied into each kind:
# the directory is how the server tells a device from a filter. The static
# archive is the syntax check. The module is what the image stages.
function(kanso_port_addon target)
	cmake_parse_arguments(ADDON "" "OUTPUT_NAME" "KIND;SOURCES;INCLUDES" ${ARGN})
	if(NOT ADDON_SOURCES)
		message(FATAL_ERROR "kanso_port_addon(${target}): no sources")
	endif()
	if(NOT ADDON_KIND)
		message(FATAL_ERROR "kanso_port_addon(${target}): KIND is required")
	endif()
	set(includes
		${KANSO_SOURCE_DIR}/libs/include/flat
		${CMAKE_CURRENT_SOURCE_DIR}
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
		${ADDON_INCLUDES})
	set(archive "kanso_port_${target}")
	add_library(${archive} STATIC ${ADDON_SOURCES})
	target_include_directories(${archive} PRIVATE ${includes})
	kanso_configure_kit(${archive})
	if(KANSO_PORTS_EXCLUDE_FROM_ALL)
		set_target_properties(${archive} PROPERTIES EXCLUDE_FROM_ALL TRUE)
	endif()
	list(GET ADDON_KIND 0 primary)
	set_target_properties(${archive} PROPERTIES KANSO_INPUT_KIND "${primary}")
	if(NOT KANSO_LINK_PROGRAMS)
		return()
	endif()

	if(ADDON_OUTPUT_NAME)
		set(oname "${ADDON_OUTPUT_NAME}")
	else()
		set(oname "${target}")
	endif()
	set(dir "${CMAKE_BINARY_DIR}/kanso-addons/input_server/${primary}")
	file(MAKE_DIRECTORY "${dir}")
	add_library(${target} MODULE ${ADDON_SOURCES})
	target_include_directories(${target} PRIVATE ${includes})
	kanso_configure_kit(${target})
	set_target_properties(${target} PROPERTIES
		PREFIX ""
		SUFFIX ""
		OUTPUT_NAME "${oname}"
		LIBRARY_OUTPUT_DIRECTORY "${dir}"
		NO_SONAME ON)
	if(KANSO_PORTS_EXCLUDE_FROM_ALL)
		set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
	endif()
	set_property(TARGET ${target} PROPERTY KANSO_INPUT_KINDS "${ADDON_KIND}")
	set_property(GLOBAL APPEND PROPERTY KANSO_PORTED_ADDONS "${target}")
	# Extra kinds are copies. add_custom_command has to be issued in the
	# directory that created the target.
	list(POP_FRONT ADDON_KIND)
	foreach(kind IN LISTS ADDON_KIND)
		set(dest "${CMAKE_BINARY_DIR}/kanso-addons/input_server/${kind}/${oname}")
		add_custom_command(TARGET ${target} POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E make_directory
				"${CMAKE_BINARY_DIR}/kanso-addons/input_server/${kind}"
			COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${target}>" "${dest}")
	endforeach()
endfunction()

# Link the add-on modules after kanso_be exists. Called from KansoShared.
function(kanso_finish_ported_addons)
	if(NOT KANSO_LINK_PROGRAMS)
		return()
	endif()
	get_property(addons GLOBAL PROPERTY KANSO_PORTED_ADDONS)
	if(NOT addons)
		return()
	endif()
	foreach(addon IN LISTS addons)
		target_link_libraries(${addon} PRIVATE kanso_be kanso)
		# BInputServerFilter, BInputServerDevice, and BInputServerMethod
		# are compiled into input_server. That binary is linked
		# --export-dynamic, and load_add_on uses RTLD_NOW, so these
		# references resolve when the server opens the module. -z defs
		# would reject them at link time.
		kanso_catalog_stub(${addon})
	endforeach()
endfunction()

function(kanso_finish_ported_apps)
	get_property(apps GLOBAL PROPERTY KANSO_PORTED_APPS)
	if(NOT apps)
		return()
	endif()
	# objcopy --redefine-sym updates .symtab and leaves .dynsym as main,
	# so the thin executable never sees the new name. Alias it at link
	# time and keep main out of the dynamic table. An exact name beats
	# the wildcard, so instantiate_* stays exported.
	set(ver "${CMAKE_BINARY_DIR}/kanso_app_module.ver")
	if(NOT EXISTS "${ver}")
		file(WRITE "${ver}"
"{
  global:
    *;
  local:
    main;
};
")
	endif()
	foreach(app IN LISTS apps)
		get_target_property(extra ${app} KANSO_EXTRA_LIBS)
		if(extra STREQUAL "extra-NOTFOUND")
			set(extra "")
		endif()
		get_target_property(oname ${app} KANSO_APP_OUTPUT)
		get_target_property(exe ${app} KANSO_APP_EXE)

		target_link_libraries(${app} PRIVATE ${extra} kanso_be kanso)
		# -Bsymbolic-functions: a function this module defines binds to
		# itself, so Deskbar's Switcher does not satisfy the Switcher app.
		# Data symbols (typeinfo) stay interposable so dynamic_cast of a
		# replicant view still sees libbe's BView.
		target_link_options(${app} PRIVATE
			"-Wl,-z,defs"
			"-Wl,-Bsymbolic-functions"
			"-Wl,--defsym=kanso_app_main=main"
			"-Wl,--version-script=${ver}")
		set_property(TARGET ${app} APPEND PROPERTY BUILD_RPATH
			"${KANSO_LIB_DIR}")
		set_property(TARGET ${app} APPEND PROPERTY BUILD_RPATH
			"\$ORIGIN/../..")
		# GetCatalog() is a hidden per-image symbol. The code now lives
		# in the module, so the stub does too.
		kanso_catalog_stub(${app})

		set(final "${CMAKE_BINARY_DIR}/lib/kanso/apps/${oname}.so")

		set_target_properties(${exe} PROPERTIES
			RUNTIME_OUTPUT_DIRECTORY "${KANSO_BIN_DIR}"
			OUTPUT_NAME "${oname}")
		add_dependencies(${exe} ${app})
		# -lName looks for libName.so. The module file is Name.so, so pass
		# that path straight to the linker. CMake would otherwise rewrite a
		# bare path into -lName.
		target_link_libraries(${exe} PRIVATE
			"-Wl,--no-as-needed" "-Wl,${final}" "-Wl,--as-needed")
		set_property(TARGET ${exe} APPEND PROPERTY LINK_DEPENDS "${final}")
		target_link_options(${exe} PRIVATE
			"-Wl,-z,defs"
			# -z defs walks into the module. ld does not search the
			# module's RUNPATH while linking the executable, so point
			# it at the kit libraries the module was linked against.
			"-Wl,-rpath-link,${KANSO_LIB_DIR}"
			"-Wl,-rpath-link,${CMAKE_BINARY_DIR}/src/kanso/libs/libkanso")
		# The stub is written into the build directory. Without this map
		# the program records that directory, and the layout check treats
		# a /home path in /usr/bin as a launcher path. Ninja compiles from
		# the build directory, so the mapped directory is ".".
		target_compile_options(${exe} PRIVATE
			"-ffile-prefix-map=${CMAKE_BINARY_DIR}=.")
		# /usr/bin/<Name> and build/kanso-bin/<Name> both find the module
		# at $ORIGIN/../lib/kanso/apps/<Name>.so. The layout check allows
		# $ORIGIN. It does not allow /usr/lib/kanso/apps.
		set_property(TARGET ${exe} PROPERTY BUILD_RPATH
			"\$ORIGIN/../lib/kanso/apps")
		set_property(TARGET ${exe} PROPERTY INSTALL_RPATH
			"\$ORIGIN/../lib/kanso/apps")
	endforeach()
endfunction()
