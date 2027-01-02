cmake_minimum_required(VERSION 3.20)
project(KansoOS
    VERSION 0.1.0
    LANGUAGES C CXX
    DESCRIPTION "Linux-native OS with Kanso userland UX"
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Haiku upstream tree — read-only reference, not built
set(HAIKU_SOURCE_DIR ${CMAKE_SOURCE_DIR}/src/haiku-upstream)

# All Kanso code lives here
set(KANSO_SOURCE_DIR ${CMAKE_SOURCE_DIR}/src/kanso)

# Global include path for ported headers
include_directories(${KANSO_SOURCE_DIR}/libs/include)

# Kits are static libraries for the tests. Shared libraries and the
# server/app programs are added in cmake/KansoShared.cmake once libkanso
# and kanso_hw exist. A static archive does not need stub symbols resolved.
include(${CMAKE_SOURCE_DIR}/cmake/KansoKit.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/KansoResources.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/KansoApps.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/KansoPackage.cmake)
option(KANSO_BUILD_KITS "Build Kanso kits, servers, and apps" ON)
option(KANSO_LINK_PROGRAMS "Link app and server executables" ON)
# Native apps in the Kanso App Store. Off for the image build: those programs
# are store packages, and a failing port must not stop the system image.
option(KANSO_BUILD_PORTS "Build native Kanso App Store applications" OFF)
# The App Store checkout: programs the image takes from it, and App-Store-Scripts-Tools-Packager/,
# the package tools. The environment variable is what the scripts read.
if(DEFINED ENV{KANSO_APP_STORE_DIR})
    set(_kanso_app_store "$ENV{KANSO_APP_STORE_DIR}")
else()
    set(_kanso_app_store "$ENV{HOME}/Kanso-App-Store")
endif()
set(KANSO_APP_STORE_DIR "${_kanso_app_store}" CACHE PATH "Kanso App Store checkout")
option(KANSO_BUILD_RC_ONLY "Build only kanso-rc and the kits it links" OFF)
if(KANSO_BUILD_RC_ONLY)
    # Host tool. The cross build consumes the installed binary via -DKANSO_RC
    # and must not compile rc with the guest compiler.
    # rc writes resources through BResources and BMessage. Those pull
    # storage and app objects that reference the interface, icon, and
    # locale kits, so this build includes that closure and nothing past it.
    add_subdirectory(src/kanso/kits/support)
    add_subdirectory(src/kanso/kits/storage)
    add_subdirectory(src/kanso/kits/app)
    # Before interface, so kanso_shared does not ask for kanso_translation.
    add_subdirectory(src/kanso/kits/shared)
    add_subdirectory(src/kanso/kits/interface)
    add_subdirectory(src/kanso/kits/locale)
    add_subdirectory(src/kanso/libs/agg)
    add_subdirectory(src/kanso/libs/icon)
    add_subdirectory(src/kanso/libs/libkanso)
    add_subdirectory(src/kanso/tools/rc)
    return()
endif()
if(KANSO_BUILD_KITS)
    # support, then storage, then app: app records a dependency on both.
    add_subdirectory(src/kanso/kits/support)
    add_subdirectory(src/kanso/kits/storage)
    add_subdirectory(src/kanso/kits/app)

    # --- Interface Kit (depends on app) ---
    add_subdirectory(src/kanso/kits/interface)

    # --- Game Kit (depends on interface; folded into libbe.so) ---
    add_subdirectory(src/kanso/kits/game)

    # --- Media Kit (depends on interface) ---
    add_subdirectory(src/kanso/kits/media)

    # --- Locale Kit (depends on app, ICU) ---
    add_subdirectory(src/kanso/kits/locale)

    # --- Text encoding (depends on locale; translation links it) ---
    add_subdirectory(src/kanso/kits/textencoding)

    # --- Translation Kit (depends on interface and textencoding) ---
    add_subdirectory(src/kanso/kits/translation)

    # libshared (DragTrackingFilter and the other shared helpers).
    # _deferred/ is excluded. Interface links it once the target exists.
    add_subdirectory(src/kanso/kits/shared)
    target_link_libraries(kanso_interface PUBLIC kanso_shared)

    # agg + icon stay static libs (libbe, not the runtime). The link probe
    # whole-archives every .a under src/kanso, which is what resolves BIconUtils.
    add_subdirectory(src/kanso/libs/agg)
    add_subdirectory(src/kanso/libs/icon)
    add_subdirectory(src/kanso/libs/mapm)
    target_link_libraries(kanso_interface PUBLIC kanso_icon)
    # libvterm, shared by Terminal and SerialConnect.
    add_subdirectory(src/kanso/libs/libvterm)
    # In-process Xlib for Ardour's YTK and for plugin effect editors.

    # --- Network Kit (placeholder; another task fills it) ---
    add_subdirectory(src/kanso/kits/network)

    # USB kit. Haiku's public classes on Linux usbfs, sysfs and uevents.
    # Ships as libdevice.so.
    add_subdirectory(src/kanso/kits/device)

    # MIDI roster. The sequencer is PipeWire or ALSA. Drivers stay in Linux.
    add_subdirectory(src/kanso/kits/midi)

    # Bluetooth devices and file transfer, over bluetooth_server.
    add_subdirectory(src/kanso/kits/bluetooth)

    # Print store. The server and the Printers preflet share it.
    add_subdirectory(src/kanso/kits/print)

    # --- Servers ---
    add_subdirectory(src/kanso/servers/app_server)
    add_subdirectory(src/kanso/servers/registrar)
    add_subdirectory(src/kanso/servers/input_server)
    add_subdirectory(src/kanso/servers/net_server)
    add_subdirectory(src/kanso/servers/mount)
    add_subdirectory(src/kanso/servers/filepicker)
    add_subdirectory(src/kanso/servers/media)
    add_subdirectory(src/kanso/servers/print)
    add_subdirectory(src/kanso/servers/printers)
    add_subdirectory(src/kanso/servers/bluetooth)
    add_subdirectory(src/kanso/servers/phones)
    add_subdirectory(src/kanso/servers/bluetooth_audio)
    add_subdirectory(src/kanso/servers/notification)

    # Tracker kit before the Tracker and Deskbar archives that link it.
    add_subdirectory(src/kanso/kits/tracker)

    # 3D kit: OpenGL (BGLView/libGL.so), SDL2, SDL3
    add_subdirectory(src/kanso/kits/3d/opengl)

    # --- Apps ---
    add_subdirectory(src/kanso/apps/Tracker)
    add_subdirectory(src/kanso/apps/Deskbar)
    add_subdirectory(src/kanso/apps/Terminal)

    # G17 tier-1 apps and preference panels. Each directory calls
    # kanso_port_program().
    set(KANSO_TIER1_APPS
        aboutsystem activitymonitor autoraise beohms charactermap clock deskcalc
        diskprobe diskusage drivesetup expander fontdemo gradients installer kanso2048 icon-o-matic
        kansotask
        launchbox magnify mandelbrot networkstatus overlayimage pairs people
        powerstatus processcontroller resedit screenshot screenrecorder serialconnect
        showimage stylededit sudoku switcher text_search workspaces
        devices musiccollection poorman mediaconverter iceweasel
        codycam mediaplayer midiplayer soundrecorder chart patchbay
        playground)
    # GLTeapot needs the guest libGL.so, which carries Mesa's desktop
    # entry points. A host build links the system libGL under that
    # soname already, so the app stays in the cross build.
    if(TARGET kanso_gl_entries)
        list(APPEND KANSO_TIER1_APPS glteapot kanso3d)
    endif()
    foreach(app IN LISTS KANSO_TIER1_APPS)
        add_subdirectory(src/kanso/apps/${app})
    endforeach()
    # The volume control: a Deskbar tray add-on, so a ported module.
    add_subdirectory(src/kanso/bin/desklink)

    # Depot is the store window. It is not in KANSO_TIER1_APPS. The
    # sandbox row is the net profile: network, its private directory,
    # no /users grant.
    add_subdirectory(src/kanso/apps/depot)

    # The image builds four programs from the App Store checkout: Mail
    # Hound's launcher (kanso-stage.sh adds the engine), the Assistant,
    # its workspace and First Night. A missing folder is an error, so an image never ships
    # without them by accident.
    foreach(_kanso_store_app
            Internet-Networking/mailhound
            Productivity-Office/assistant
            Productivity-Office/assistant-workspace
            Multimedia-Audio/first-night)
        if(NOT EXISTS "${KANSO_APP_STORE_DIR}/${_kanso_store_app}/CMakeLists.txt")
            message(FATAL_ERROR
                "${KANSO_APP_STORE_DIR}/${_kanso_store_app} is missing. "
                "Set KANSO_APP_STORE_DIR to a Kanso App Store checkout.")
        endif()
        get_filename_component(_kanso_store_name "${_kanso_store_app}" NAME)
        add_subdirectory("${KANSO_APP_STORE_DIR}/${_kanso_store_app}"
            "${CMAKE_BINARY_DIR}/ports/${_kanso_store_name}")
    endforeach()
    # Vision is a store package, not part of the image. Add it on its own:
    # KANSO_BUILD_PORTS configures every sibling, and one of those can fail
    # before Vision is reached.
    if(EXISTS "${KANSO_APP_STORE_DIR}/Internet-Networking/vision/CMakeLists.txt")
        set(KANSO_PORTS_EXCLUDE_FROM_ALL TRUE)
        set_property(GLOBAL APPEND PROPERTY KANSO_PACKAGE_NET_YES Vision)
        add_subdirectory("${KANSO_APP_STORE_DIR}/Internet-Networking/vision"
            "${CMAKE_BINARY_DIR}/ports/vision")
        unset(KANSO_PORTS_EXCLUDE_FROM_ALL)
    endif()
    # Store packages only. Targets stay off the default all target so an
    # image build that turns this on does not copy them into /usr/bin.
    # The programs added above are skipped. shared/ holds libraries that
    # are configured on their own.
    if(KANSO_BUILD_PORTS)
        set(KANSO_PORTS_EXCLUDE_FROM_ALL TRUE)
        set_property(GLOBAL PROPERTY KANSO_PACKAGE_NET_YES
            BeNetTris BeShare BDirectConnect CDPlayer
            friss FtpPositive GoingDown HaikuWebSearch
            RCClient RCServer Vision VNCViewer VWGet Weather)
        file(GLOB _kanso_port_files
            "${KANSO_APP_STORE_DIR}/*/*/CMakeLists.txt")
        list(FILTER _kanso_port_files EXCLUDE REGEX
            "/(Unfinished/[^/]+|mailhound|assistant|assistant-workspace|first-night|vision|kansotask)/CMakeLists.txt$")
        foreach(_kanso_port_file IN LISTS _kanso_port_files)
            get_filename_component(_kanso_port_dir "${_kanso_port_file}" DIRECTORY)
            get_filename_component(_kanso_port_name "${_kanso_port_dir}" NAME)
            add_subdirectory("${_kanso_port_dir}"
                "${CMAKE_BINARY_DIR}/ports/${_kanso_port_name}")
        endforeach()
    endif()
    # Settings took over deskbar, input, locale, network, printers, time and
    # tracker, and the accounts of users. It still compiles files from some of
    # those folders. users is the first-run setup of a new PC.
    set(KANSO_TIER1_PREFS
        appearance backgrounds datatranslations filetypes keymap media
        notifications screen settings shortcuts sounds bluetooth joystick users)
    foreach(pref IN LISTS KANSO_TIER1_PREFS)
        add_subdirectory(src/kanso/preferences/${pref})
    endforeach()
endif()

# enable_testing() has to run before any add_test / gtest_discover_tests.
option(KANSO_BUILD_TESTS "Build test suites" ON)
if(KANSO_BUILD_TESTS)
    enable_testing()
    include(${CMAKE_SOURCE_DIR}/cmake/KansoTesting.cmake)
endif()

# The app directories are added above, before enable_testing(), so a
# test registered there is ignored. These scripts do not need a built target.
if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_test(NAME iceweasel_series
        COMMAND ${CMAKE_SOURCE_DIR}/src/kanso/apps/iceweasel/tests/check_series.sh)
endif()

# Network tests need GTest, which KansoTesting defines above. The kit
# itself is configured earlier, before that target exists.
if(KANSO_BUILD_TESTS AND KANSO_BUILD_KITS AND TARGET kanso_network AND TARGET GTest::gtest_main)
    add_subdirectory(src/kanso/kits/network/tests)
endif()

# libkanso: libroot replacement. Builds and links without the kits.
add_subdirectory(src/kanso/libs/libkanso)

# KPac v1 container. The kpac CLI is built from src/kanso/tools.
add_subdirectory(src/kanso/libs/libkpac)
# Depot's directory is configured before this library exists.
if(TARGET kanso_port_Depot)
    target_link_libraries(kanso_port_Depot PUBLIC libkpac_solv libkpac)
endif()
if(TARGET Depot)
    target_link_libraries(Depot PRIVATE libkpac_solv libkpac)
endif()
foreach(_target kanso_port_Settings Settings)
    if(TARGET ${_target})
        target_link_libraries(${_target} PRIVATE libkpac_solv libkpac)
    endif()
endforeach()
if(TARGET depot-catalog-test)
    target_link_libraries(depot-catalog-test PRIVATE libkpac)
    if(KANSO_BUILD_TESTS)
        add_test(NAME depot_catalog COMMAND depot-catalog-test)
    endif()
endif()

if(KANSO_BUILD_TESTS AND TARGET kanso AND TARGET GTest::gtest_main)
    add_subdirectory(src/kanso/kits/media/tests)
    if(KANSO_BUILD_KITS)
        add_subdirectory(src/kanso/kits/interface/tests)
        add_subdirectory(src/kanso/kits/app/tests)
        add_subdirectory(src/kanso/kits/support/tests)
        add_subdirectory(src/kanso/kits/storage/tests/shared)
        add_subdirectory(src/kanso/kits/locale/tests)
        add_subdirectory(src/kanso/kits/midi/tests)
    endif()
endif()

# Display and input. Links and runs without the kits.
add_subdirectory(src/kanso/libs/hw)
add_subdirectory(src/kanso/tools)

# AOS Init fork. AILang sources, not part of libkanso.
add_subdirectory(src/kanso/init)

if(KANSO_BUILD_TESTS)
    add_subdirectory(src/kanso/libs/tests)
    if(TARGET GTest::gtest_main AND TARGET kanso_port_PoorMan)
        add_subdirectory(src/kanso/apps/poorman/tests)
    endif()
    if(TARGET GTest::gtest_main AND TARGET kanso_port_Devices)
        add_subdirectory(src/kanso/apps/devices/tests)
    endif()
    if(TARGET GTest::gtest_main AND TARGET kanso_port_MusicCollection)
        add_subdirectory(src/kanso/apps/musiccollection/tests)
    endif()
    if(TARGET kanso_tracker)
        add_subdirectory(src/kanso/kits/tracker/tests)
    endif()
    if(KANSO_BUILD_KITS)
        add_subdirectory(src/kanso/servers/srv_tests)
        if(TARGET GTest::gtest_main)
            add_subdirectory(src/kanso/servers/bluetooth/tests)
            add_subdirectory(src/kanso/servers/bluetooth_audio/tests)
            add_subdirectory(src/kanso/kits/bluetooth/tests)
        endif()
    endif()
endif()

# app_server's directory is added with the kits, before GTest and libkanso
# exist. Tests and the optional programs link those, so they are added here.
if(KANSO_BUILD_TESTS AND KANSO_BUILD_KITS AND TARGET kanso_app_server)
    add_subdirectory(src/kanso/servers/app_server/tests)
endif()
if(KANSO_BUILD_KITS)
    include(${CMAKE_SOURCE_DIR}/cmake/KansoShared.cmake)
endif()

# Native builds compile kanso-rc when the kits it links are part of this
# build. Kits off has no interface or storage targets for it. A cross
# build must be given -DKANSO_RC.
if(NOT CMAKE_CROSSCOMPILING AND NOT KANSO_RC AND KANSO_BUILD_KITS AND TARGET kanso)
    add_subdirectory(src/kanso/tools/rc)
    set(KANSO_RC "$<TARGET_FILE:kanso-rc>")
endif()

if(KANSO_BUILD_TESTS AND KANSO_BUILD_KITS AND NOT CMAKE_CROSSCOMPILING
        AND TARGET kanso_storage AND TARGET kanso-rc)
    add_subdirectory(src/kanso/kits/storage/tests)
endif()

# Kanso command-line tools, and the system MIME types they install at boot.
if(KANSO_BUILD_KITS AND TARGET kanso_be)
    add_subdirectory(src/kanso/bin)
    if(KANSO_RC)
        add_subdirectory(src/kanso/data/mime_db)
        add_subdirectory(src/kanso/data/directory_attrs)
    endif()
endif()

if(KANSO_BUILD_TESTS AND KANSO_BUILD_KITS AND NOT CMAKE_CROSSCOMPILING
		AND TARGET kanso_be AND TARGET kanso_registrar_bin AND TARGET kanso-rc)
	add_subdirectory(src/kanso/servers/registrar/tests)
endif()

# Host-only. The tests probe files and a fake sysfs tree. They do not mount.
if(KANSO_BUILD_TESTS AND KANSO_BUILD_KITS AND NOT CMAKE_CROSSCOMPILING
		AND TARGET kanso_be AND TARGET kanso_mount)
	add_subdirectory(src/kanso/servers/mount/tests)
endif()

# Translators (APP-032). Own block: the apps lane adds programs above.
if(KANSO_BUILD_KITS AND TARGET kanso_be AND TARGET kanso_translation_so)
	add_subdirectory(src/kanso/add-ons/translators)
endif()

# Media add-ons (G27). Kits create kanso_media_plugin; KansoShared creates
# kanso_be and KANSO_LIB_DIR. The plugin list skips itself when pkg-config
# has no ffmpeg.
if(KANSO_BUILD_KITS AND TARGET kanso_be AND TARGET kanso_media_plugin)
	add_subdirectory(src/kanso/add-ons/media/plugins)
endif()

# Native job-cap check. The dev image is not a cross compile, and neither
# is a host build. The Buildroot package build is, so it skips this.
if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	add_subdirectory(tests/selfhost)
endif()

kanso_attach_recorded_resources()
