# Shared kits an application links, in the sonames Kanso uses.
# Static archives stay for the tests. Grouping follows the upstream Jamfiles:
#   libbe.so          app, interface, locale, storage, support, plus the
#                     static libshared, libicon, and libagg that Kanso folds in
#   libbnetapi.so     network kit (src/kits/network/libnetapi)
#   libtracker.so     tracker kit
#   libtranslation.so translation kit, with libtextencoding's objects inside
#                     (upstream links that as its own shared library; nothing
#                     here dlopens libtextencoding.so)
# Programs link these with -z defs. A missing symbol is a real link failure.

set(KANSO_SYMBOL_VERSIONS "${CMAKE_BINARY_DIR}/kanso-symbol-versions.ver")
execute_process(
	COMMAND /bin/sh "${CMAKE_SOURCE_DIR}/scripts/symbol_versions.sh"
		"${CMAKE_SOURCE_DIR}/src/kanso"
	OUTPUT_FILE "${KANSO_SYMBOL_VERSIONS}"
	COMMAND_ERROR_IS_FATAL ANY)

set(KANSO_LIB_DIR "${CMAKE_BINARY_DIR}/kanso-lib")
set(KANSO_BIN_DIR "${CMAKE_BINARY_DIR}/kanso-bin")

find_package(PkgConfig REQUIRED)
pkg_check_modules(KANSO_ICU REQUIRED icu-uc icu-i18n)
pkg_check_modules(KANSO_SSL REQUIRED openssl)
pkg_check_modules(KANSO_FT REQUIRED freetype2)
pkg_check_modules(KANSO_DRM REQUIRED libdrm)
pkg_check_modules(KANSO_CURL REQUIRED libcurl)
pkg_check_modules(KANSO_BLKID REQUIRED blkid)
include(${CMAKE_CURRENT_LIST_DIR}/KansoPipeWire.cmake)
pkg_check_modules(KANSO_AUDIO_ALSA alsa)
find_package(Threads REQUIRED)

function(kanso_shared_library target soname)
	add_library(${target} SHARED "${CMAKE_SOURCE_DIR}/cmake/kanso_shared_anchor.cpp")
	set_target_properties(${target} PROPERTIES
		OUTPUT_NAME "${soname}"
		LIBRARY_OUTPUT_DIRECTORY "${KANSO_LIB_DIR}")
	target_link_options(${target} PRIVATE
		"-Wl,-z,defs"
		"-Wl,--version-script=${KANSO_SYMBOL_VERSIONS}")
endfunction()

# Whole-archive via the archive path, not the target, so PUBLIC kit edges
# are not linked a second time.
function(kanso_whole_archive target)
	set(files "")
	foreach(arc ${ARGN})
		add_dependencies(${target} ${arc})
		# The archive is named on the link line, not as a CMake library, so
		# Ninja would not relink when its contents change.
		set_property(TARGET ${target} APPEND PROPERTY
			LINK_DEPENDS "$<TARGET_FILE:${arc}>")
		list(APPEND files "$<TARGET_FILE:${arc}>")
	endforeach()
	list(JOIN files " " joined)
	target_link_options(${target} PRIVATE
		"SHELL:-Wl,--whole-archive ${joined} -Wl,--no-whole-archive")
endfunction()

# GetCatalog() is a hidden per-image symbol (liblocalestub.a upstream).
# libbe already has it via the locale kit. Every other shared library
# whose objects call it needs its own copy.
function(kanso_catalog_stub target)
	target_sources(${target} PRIVATE
		"${KANSO_SOURCE_DIR}/kits/locale/CatalogStub.cpp")
	kanso_adopt_build(${target} kanso_locale)
endfunction()

function(kanso_adopt_build exe lib)
	target_include_directories(${exe} PRIVATE
		"$<TARGET_PROPERTY:${lib},INCLUDE_DIRECTORIES>")
	target_compile_definitions(${exe} PRIVATE
		"$<TARGET_PROPERTY:${lib},COMPILE_DEFINITIONS>")
	target_compile_options(${exe} PRIVATE
		"$<TARGET_PROPERTY:${lib},COMPILE_OPTIONS>")
endfunction()

kanso_shared_library(kanso_be be)
# libshared.a is static upstream and is folded into the libraries that call
# it. Three objects reach outside libbe: IconButton and BitmapButton call
# BTranslationUtils::GetBitmap, and QueryFile calls MatchArchivedVolume.
# Those go with translation and tracker. The rest only need libbe.
kanso_whole_archive(kanso_be
	kanso_support kanso_storage kanso_app kanso_interface
	kanso_locale kanso_icon kanso_agg kanso_game)
set(_shared_obj_dir
	"${CMAKE_BINARY_DIR}/src/kanso/kits/shared/CMakeFiles/kanso_shared.dir")
set(_be_shared "${KANSO_LIB_DIR}/libkanso_shared_be.a")
add_custom_command(
	OUTPUT "${_be_shared}"
	COMMAND ${CMAKE_COMMAND} -E make_directory "${KANSO_LIB_DIR}"
	COMMAND ${CMAKE_COMMAND} -E copy
		"${CMAKE_BINARY_DIR}/src/kanso/kits/shared/libkanso_shared.a"
		"${_be_shared}"
	COMMAND ${CMAKE_AR} d "${_be_shared}"
		IconButton.cpp.o BitmapButton.cpp.o QueryFile.cpp.o
	DEPENDS kanso_shared
	VERBATIM)
add_custom_target(kanso_shared_for_be DEPENDS "${_be_shared}")
add_dependencies(kanso_be kanso_shared_for_be)
set_property(TARGET kanso_be APPEND PROPERTY LINK_DEPENDS "${_be_shared}")
target_link_options(kanso_be PRIVATE
	"SHELL:-Wl,--whole-archive ${_be_shared} -Wl,--no-whole-archive")
target_link_libraries(kanso_be PRIVATE kanso ${KANSO_ICU_LIBRARIES} z zstd m)
kanso_add_resources(kanso_be
	"${KANSO_SOURCE_DIR}/kits/libbe/libbe_version.rdef"
	"${KANSO_SOURCE_DIR}/kits/libbe/CountryFlags.rdef"
	"${KANSO_SOURCE_DIR}/kits/libbe/Icons.rdef"
	"${KANSO_SOURCE_DIR}/kits/libbe/LanguageFlags.rdef")

kanso_shared_library(kanso_media_so media)
kanso_whole_archive(kanso_media_so kanso_media)
kanso_catalog_stub(kanso_media_so)
target_link_libraries(kanso_media_so PRIVATE
	kanso_media_plugin kanso_be kanso Threads::Threads)
if(KANSO_AUDIO_PW_FOUND)
	target_link_libraries(kanso_media_so PRIVATE dl)
endif()

kanso_shared_library(kanso_translation_so translation)
kanso_whole_archive(kanso_translation_so kanso_translation kanso_textencoding)
kanso_catalog_stub(kanso_translation_so)
add_dependencies(kanso_translation_so kanso_shared)
target_link_libraries(kanso_translation_so PRIVATE
	kanso_be kanso ${KANSO_ICU_LIBRARIES}
	"${_shared_obj_dir}/IconButton.cpp.o"
	"${_shared_obj_dir}/BitmapButton.cpp.o")

kanso_shared_library(kanso_bnetapi bnetapi)
kanso_whole_archive(kanso_bnetapi kanso_network)
# Whole-archive names the .a, so kanso_network's CURL::libcurl does not
# come along (same as libdrm for app_server).
target_link_libraries(kanso_bnetapi PRIVATE
	kanso_be kanso ${KANSO_SSL_LIBRARIES} ${KANSO_ICU_LIBRARIES}
	${KANSO_CURL_LIBRARIES})

# Not "bluetooth": BlueZ's library has that name, and ported programs that
# look for it must not find this one.
if(TARGET kanso_bluetooth)
	kanso_shared_library(kanso_btkit btkit)
	kanso_whole_archive(kanso_btkit kanso_bluetooth)
	kanso_catalog_stub(kanso_btkit)
	target_link_libraries(kanso_btkit PRIVATE
		${KANSO_OPENOBEX_LIBRARY} kanso_be kanso Threads::Threads)
endif()

kanso_shared_library(kanso_device_so device)
kanso_whole_archive(kanso_device_so kanso_device)
target_link_libraries(kanso_device_so PRIVATE kanso_be kanso Threads::Threads)

kanso_shared_library(kanso_tracker_so tracker)
kanso_whole_archive(kanso_tracker_so kanso_tracker)
kanso_catalog_stub(kanso_tracker_so)
add_dependencies(kanso_tracker_so kanso_shared)
target_link_libraries(kanso_tracker_so PRIVATE
	kanso_be kanso_translation_so kanso m
	"${_shared_obj_dir}/QueryFile.cpp.o")
kanso_add_resources(kanso_tracker_so
	"${KANSO_SOURCE_DIR}/kits/tracker/TrackerIcons.rdef"
	"${KANSO_SOURCE_DIR}/kits/tracker/libtracker.rdef")

# libGL.so is BGLView plus the desktop gl* entry points. libglapi only
# exports the dispatch table. libEGL owns the surfaceless display.
# libGLU.so is the two calls GLTeapot makes.
if(TARGET kanso_gl_entries)
	kanso_shared_library(kanso_gl GL)
	kanso_whole_archive(kanso_gl kanso_opengl kanso_gl_entries)
	target_link_libraries(kanso_gl PUBLIC ${KANSO_GL_DRIVER_LIBS})
	target_link_libraries(kanso_gl PRIVATE kanso_be kanso Threads::Threads)

	kanso_shared_library(kanso_glu_so GLU)
	kanso_whole_archive(kanso_glu_so kanso_glu)
	target_link_libraries(kanso_glu_so PRIVATE kanso_gl m)
endif()

if(NOT KANSO_LINK_PROGRAMS)
	return()
endif()

function(kanso_program target)
	set_target_properties(${target} PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${KANSO_BIN_DIR}")
	target_link_options(${target} PRIVATE "-Wl,-z,defs")
	kanso_configure_kit(${target})
	# B_TRANSLATE calls the hidden per-image GetCatalog().
	kanso_catalog_stub(${target})
endfunction()

add_executable(kanso_app_server_bin
	"${KANSO_SOURCE_DIR}/servers/app_server/main.cpp")
set_target_properties(kanso_app_server_bin PROPERTIES OUTPUT_NAME app_server)
kanso_adopt_build(kanso_app_server_bin kanso_app_server)
kanso_program(kanso_app_server_bin)
kanso_whole_archive(kanso_app_server_bin kanso_app_server kanso_hw)
# Whole-archive names the .a, so kanso_hw's public -ldrm does not come along.
target_link_libraries(kanso_app_server_bin PRIVATE
	kanso_be kanso ${KANSO_FT_LIBRARIES} ${KANSO_DRM_LIBRARIES})
kanso_add_resources(kanso_app_server_bin
	"${KANSO_SOURCE_DIR}/servers/app_server/app_server.rdef")

add_executable(app_server_fbsmoke
	"${KANSO_SOURCE_DIR}/servers/app_server/app_server_fbsmoke.cpp")
kanso_adopt_build(app_server_fbsmoke kanso_app_server)
kanso_program(app_server_fbsmoke)
kanso_whole_archive(app_server_fbsmoke kanso_app_server kanso_hw)
target_link_libraries(app_server_fbsmoke PRIVATE
	kanso_be kanso ${KANSO_FT_LIBRARIES} ${KANSO_DRM_LIBRARIES})

kanso_program(kanso_registrar_bin)
kanso_adopt_build(kanso_registrar_bin kanso_registrar)
kanso_whole_archive(kanso_registrar_bin kanso_registrar)
target_link_libraries(kanso_registrar_bin PRIVATE kanso_be kanso)

kanso_program(kanso_input_server_bin)
kanso_adopt_build(kanso_input_server_bin kanso_input_server)
kanso_whole_archive(kanso_input_server_bin kanso_input_server kanso_hw)
target_link_libraries(kanso_input_server_bin PRIVATE
	kanso_be kanso ${KANSO_DRM_LIBRARIES})
# Add-ons subclass the classes in this binary. dlopen resolves them
# only if the executable exports its dynamic symbols.
target_link_options(kanso_input_server_bin PRIVATE "-Wl,--export-dynamic")

kanso_program(net_server)
kanso_adopt_build(net_server kanso_net_server)
kanso_whole_archive(net_server kanso_net_server)
target_link_libraries(net_server PRIVATE kanso_bnetapi kanso_be kanso)

if(TARGET notification_server)
	kanso_program(notification_server)
	kanso_adopt_build(notification_server kanso_notification_server)
	kanso_whole_archive(notification_server kanso_notification_server
		kanso_notification)
	target_link_libraries(notification_server PRIVATE kanso_be kanso)
endif()

kanso_program(mount_server)
kanso_adopt_build(mount_server kanso_mount)
kanso_whole_archive(mount_server kanso_mount)
target_link_libraries(mount_server PRIVATE
	kanso_be kanso ${KANSO_BLKID_LIBRARIES} Threads::Threads)

# The file window for jailed apps. BFilePanel is in libtracker.
kanso_program(kanso-filepicker)
kanso_adopt_build(kanso-filepicker kanso_filepicker)
kanso_whole_archive(kanso-filepicker kanso_filepicker)
target_link_libraries(kanso-filepicker PRIVATE
	kanso_tracker_so kanso_be kanso Threads::Threads)

if(TARGET print_server)
	kanso_program(print_server)
	kanso_adopt_build(print_server kanso_print_server)
	kanso_whole_archive(print_server kanso_print_server)
	# zlib packs the pages of the PDF.
	target_link_libraries(print_server PRIVATE
		kanso_print kanso_be kanso z Threads::Threads)
endif()
# kanso-printers is plain C++ on libcups, like kanso-camera on libjpeg.
if(TARGET kanso-printers)
	set_target_properties(kanso-printers PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
	target_link_options(kanso-printers PRIVATE "-Wl,-z,defs")
endif()
# print_check is a proof program. It stays out of /usr/bin so a later
# deskbar stage does not put it on a menu.
if(TARGET print_check)
	set_target_properties(print_check PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
	target_link_options(print_check PRIVATE "-Wl,-z,defs")
	kanso_configure_kit(print_check)
	target_link_libraries(print_check PRIVATE
		kanso_print kanso_be kanso)
endif()
# The no-net window probe. Not installed under /usr/bin.
if(TARGET kanso-nonet-probe)
	target_link_options(kanso-nonet-probe PRIVATE "-Wl,-z,defs")
	kanso_configure_kit(kanso-nonet-probe)
	target_link_libraries(kanso-nonet-probe PRIVATE kanso_be kanso)
endif()

# bluetooth_server speaks the kernel management socket. It runs as root
# because changing an adapter requires CAP_NET_ADMIN. bluetooth_check stays
# out of /usr/bin so a later deskbar stage does not menu it.
if(TARGET bluetooth_server)
	kanso_program(bluetooth_server)
	kanso_adopt_build(bluetooth_server kanso_bluetooth_server)
	kanso_whole_archive(bluetooth_server kanso_bluetooth_server)
	target_link_libraries(bluetooth_server PRIVATE kanso_be kanso)
endif()
if(TARGET phone_server)
	set_target_properties(phone_server PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
	target_link_options(phone_server PRIVATE "-Wl,-z,defs")
	kanso_configure_kit(phone_server)
	target_link_libraries(phone_server PRIVATE
		kanso_btkit kanso_be kanso Threads::Threads)
endif()
# Not a BApplication, so no catalog stub.
if(TARGET bluetooth_audio)
	set_target_properties(bluetooth_audio PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
	target_link_directories(bluetooth_audio PRIVATE
		${KANSO_AUDIO_PW_LIBRARY_DIRS})
	target_link_options(bluetooth_audio PRIVATE "-Wl,-z,defs")
	target_link_libraries(bluetooth_audio PRIVATE kanso_bluetooth_sink
		${KANSO_SBC_LIBRARY} ${KANSO_AUDIO_PW_LIBRARIES} m Threads::Threads)
endif()
if(TARGET joystick_check)
	kanso_configure_kit(joystick_check)
	target_link_libraries(joystick_check PRIVATE kanso_be kanso)
endif()
if(TARGET bluetooth_check)
	set_target_properties(bluetooth_check PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
	target_link_options(bluetooth_check PRIVATE "-Wl,-z,defs")
	kanso_configure_kit(bluetooth_check)
	target_link_libraries(bluetooth_check PRIVATE kanso_be kanso)
endif()

if(TARGET media_server)
	kanso_program(media_server)
	kanso_adopt_build(media_server kanso_media_server)
	kanso_whole_archive(media_server kanso_media_server)
	target_link_libraries(media_server PRIVATE
		kanso_media kanso_be kanso Threads::Threads)
endif()

if(TARGET media_presenter)
	kanso_program(media_presenter)
	target_include_directories(media_presenter PRIVATE
		${KANSO_AUDIO_ALSA_INCLUDE_DIRS})
	target_link_directories(media_presenter PRIVATE
		${KANSO_AUDIO_ALSA_LIBRARY_DIRS})
	target_link_libraries(media_presenter PRIVATE
		kanso_media kanso_be kanso ${KANSO_AUDIO_ALSA_LIBRARIES}
		m Threads::Threads)
	if(KANSO_AUDIO_PW_FOUND)
		target_compile_definitions(media_presenter PRIVATE KANSO_HAVE_PIPEWIRE)
		target_include_directories(media_presenter PRIVATE
			${KANSO_AUDIO_PW_INCLUDE_DIRS})
		target_link_directories(media_presenter PRIVATE
			${KANSO_AUDIO_PW_LIBRARY_DIRS})
		target_link_libraries(media_presenter PRIVATE
			${KANSO_AUDIO_PW_LIBRARIES})
	endif()
endif()
if(TARGET media_check AND KANSO_AUDIO_ALSA_FOUND)
	kanso_program(media_check)
	target_include_directories(media_check PRIVATE
		${KANSO_AUDIO_ALSA_INCLUDE_DIRS})
	target_link_directories(media_check PRIVATE
		${KANSO_AUDIO_ALSA_LIBRARY_DIRS})
	target_link_libraries(media_check PRIVATE
		kanso_media kanso_be kanso ${KANSO_AUDIO_ALSA_LIBRARIES}
		m Threads::Threads)
endif()
# Not a BApplication, so no catalog stub. Same shape as kanso-audio-policy.
# The test client stays out of /usr/bin.
if(TARGET kanso-camera)
	set_target_properties(kanso-camera PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${KANSO_BIN_DIR}")
	target_link_options(kanso-camera PRIVATE "-Wl,-z,defs")
	target_link_libraries(kanso-camera PRIVATE
		${KANSO_JPEG_LIBRARIES} Threads::Threads)
endif()
# The Assistant door is a plain C program, not a BApplication.
# Its CMakeLists runs before KANSO_BIN_DIR exists.
if(TARGET assistant-api)
	set_target_properties(assistant-api PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${KANSO_BIN_DIR}"
		OUTPUT_NAME "assistant-api")
	target_link_options(assistant-api PRIVATE "-Wl,-z,defs")
endif()
if(TARGET kanso-camera-test)
	set_target_properties(kanso-camera-test PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
	target_link_options(kanso-camera-test PRIVATE "-Wl,-z,defs")
	target_link_libraries(kanso-camera-test PRIVATE Threads::Threads)
endif()
if(TARGET kanso-audio-policy AND KANSO_AUDIO_ALSA_FOUND)
	set_target_properties(kanso-audio-policy PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${KANSO_BIN_DIR}")
	target_include_directories(kanso-audio-policy PRIVATE
		${KANSO_AUDIO_ALSA_INCLUDE_DIRS})
	target_link_directories(kanso-audio-policy PRIVATE
		${KANSO_AUDIO_ALSA_LIBRARY_DIRS})
	target_link_options(kanso-audio-policy PRIVATE "-Wl,-z,defs")
	target_compile_options(kanso-audio-policy PRIVATE -Wall -Wextra)
	target_link_libraries(kanso-audio-policy PRIVATE
		${KANSO_AUDIO_ALSA_LIBRARIES})
endif()

if(TARGET mail_daemon)
	# The module, not the thin executable, owns the mail archives.
	# kanso_finish_ported_apps() links the kits and the stub exe.
	kanso_whole_archive(mail_daemon kanso_mail_daemon kanso_mail)
endif()

kanso_program(FileManager)
target_link_libraries(FileManager PRIVATE kanso_tracker_so kanso_be kanso)

kanso_program(Deskbar)
target_link_libraries(Deskbar PRIVATE
	kanso_tracker_so kanso_be kanso_translation_so kanso)

kanso_program(Terminal)
kanso_adopt_build(Terminal kanso_terminal)
kanso_whole_archive(Terminal kanso_terminal)
# BFilePanel lives in libtracker, same as upstream.
target_link_libraries(Terminal PRIVATE
	kanso_be kanso_translation_so kanso_tracker_so kanso)

if(KANSO_LINK_PROGRAMS)
	add_executable(game_smoke
		"${KANSO_SOURCE_DIR}/kits/game/tests/game_smoke.cpp")
	set_target_properties(game_smoke PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/kanso")
	target_link_options(game_smoke PRIVATE "-Wl,-z,defs")
	kanso_configure_kit(game_smoke)
	kanso_catalog_stub(game_smoke)
	target_link_libraries(game_smoke PRIVATE kanso_be kanso m)
endif()

kanso_finish_ported_apps()
kanso_finish_ported_addons()

# Host checks for the app-module rule. The probe executable is a ported
# app; these binaries are not installed.
if(KANSO_BUILD_TESTS AND TARGET GTest::gtest_main AND TARGET kanso_bin_repl_probe)
	add_executable(repl_pie_bare
		"${KANSO_SOURCE_DIR}/libs/libkanso/image/tests/repl/repl_pie_bare.c")
	set_target_properties(repl_pie_bare PROPERTIES POSITION_INDEPENDENT_CODE ON)

	add_library(repl_item_addon MODULE
		"${KANSO_SOURCE_DIR}/libs/libkanso/image/tests/repl/repl_item_addon.c")
	set_target_properties(repl_item_addon PROPERTIES
		PREFIX ""
		OUTPUT_NAME repl_item_addon)

	add_executable(repl_kit_tests
		"${KANSO_SOURCE_DIR}/libs/libkanso/image/tests/repl/ReplKitTest.cpp")
	target_include_directories(repl_kit_tests PRIVATE
		${CMAKE_BINARY_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/kits/support
		${KANSO_SOURCE_DIR}/kits/app
		${KANSO_SOURCE_DIR}/kits/interface
		${KANSO_SOURCE_DIR}/kits/storage)
	target_compile_features(repl_kit_tests PRIVATE cxx_std_17)
	target_link_libraries(repl_kit_tests PRIVATE kanso_be kanso GTest::gtest_main)
	# The clash test is only meaningful if this executable exports
	# repl_clash_marker into the dynamic symbol table.
	target_link_options(repl_kit_tests PRIVATE "-rdynamic")
	add_dependencies(repl_kit_tests
		kanso_bin_repl_probe repl_pie_bare repl_item_addon)
	file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/repl_paths.h" CONTENT
"#define REPL_PROBE \"$<TARGET_FILE:kanso_bin_repl_probe>\"
#define REPL_BARE \"$<TARGET_FILE:repl_pie_bare>\"
#define REPL_ITEM \"$<TARGET_FILE:repl_item_addon>\"
")
	include(GoogleTest)
	gtest_discover_tests(repl_kit_tests)
endif()
