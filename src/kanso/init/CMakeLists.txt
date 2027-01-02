# AOS Init fork. The host AILang compiler emits a static ELF (no libc).
# Import.* is resolved from the process cwd, so every compile runs in
# this directory. The buildroot hook in package/kanso/kanso.mk does the
# same and installs the binaries as /sbin/init and /usr/sbin/kanso-svc.

set(AILANG_COMPILER "/home/bob/Ailang-Self-Hosting-/ailang.x"
    CACHE FILEPATH "AILang compiler used to build Kanso PID 1")

if(EXISTS "${AILANG_COMPILER}")
    set(KANSO_INIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set(KANSO_INIT_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-init")
    set(KANSO_SVC_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-svc")
    set(KANSO_BOOTSPLASH_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-bootsplash")
    set(KANSO_LOGIN_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-login")
    set(KANSO_ACCOUNTS_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-accounts")
    set(KANSO_STUB_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-svc-stub")
    set(KANSO_FTK_SERVE_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-ftk-serve")
    set(KANSO_FTSRV_SERVE_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-ftsrv-serve")
    set(KANSO_FTPROBE_CHECK_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-ftprobe-check")
    set(KANSO_USB_CHECK_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-usb-session-check")
    set(KANSO_PAD_CHECK_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-dev-pad-check")
    set(KANSO_WRITE_CHECK_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-util-write-check")
    set(KANSO_CARDS_CHECK_BIN "${CMAKE_CURRENT_BINARY_DIR}/kanso-dev-cards-check")

    add_custom_command(
        OUTPUT "${KANSO_STUB_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/stub_service.ailang -o "${KANSO_STUB_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/stub_service.ailang
            Control.ailang
            FileTreeGate.ailang
            Util.ailang
            Syscalls.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_SVC_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" ServiceDaemonMain.ailang -o "${KANSO_SVC_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            "${KANSO_STUB_BIN}"
            ServiceDaemonMain.ailang
            ServiceDaemon.ailang
            Control.ailang
            FileTreeGate.ailang
            Util.ailang
            Syscalls.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_INIT_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" Init.ailang -o "${KANSO_INIT_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            "${KANSO_SVC_BIN}"
            Init.ailang
            Schema.ailang
            VFS_Schema.ailang
            OS/FileTree.ailang
            OS/FileTreeEdit.ailang
            OS/UUIDStore.ailang
            OS/Capabilities.ailang
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Schema.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/FileTree.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/FileTreeEdit.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/UUIDStore.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Capabilities.ailang"
            Control.ailang
            FileTreeServe.ailang
            FileTreeCap.ailang
            FileTreeKernel.ailang
            FileTreeNotice.ailang
            FileTreeGate.ailang
            FtProbe.ailang
            AppList.ailang
            Util.ailang
            Syscalls.ailang
            Login.ailang
            Sessions.ailang
            DeviceBroker.ailang
            UsbSession.ailang
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Login.ailang"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_BOOTSPLASH_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" BootSplash.ailang -o "${KANSO_BOOTSPLASH_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            BootSplash.ailang
            ScreenMirror.ailang
            Util.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_LOGIN_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" LoginScreen.ailang -o "${KANSO_LOGIN_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            LoginScreen.ailang
            ScreenMirror.ailang
            Util.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_ACCOUNTS_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" Accounts.ailang -o "${KANSO_ACCOUNTS_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            "${KANSO_LOGIN_BIN}"
            Accounts.ailang
            ClockSet.ailang
            Setup.ailang
            Login.ailang
            OS/Schema.ailang
            OS/Login.ailang
            OS/Capabilities.ailang
            Util.ailang
            Syscalls.ailang
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Setup.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Schema.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Login.ailang"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_FTK_SERVE_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/ftk_serve.ailang -o "${KANSO_FTK_SERVE_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/ftk_serve.ailang
            FileTreeKernel.ailang
            FtProbe.ailang
            FileTreeNotice.ailang
            FileTreeGate.ailang
            VFS_Schema.ailang
            Login.ailang
            Util.ailang
            Syscalls.ailang
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Schema.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/FileTree.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/FileTreeEdit.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/UUIDStore.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Capabilities.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Login.ailang"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_FTSRV_SERVE_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/ftsrv_serve.ailang -o "${KANSO_FTSRV_SERVE_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/ftsrv_serve.ailang
            FileTreeServe.ailang
            FileTreeCap.ailang
            FtProbe.ailang
            FileTreeNotice.ailang
            FileTreeGate.ailang
            AppList.ailang
            Control.ailang
            Util.ailang
            Syscalls.ailang
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/FileTree.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/FileTreeEdit.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/UUIDStore.ailang"
            "${CMAKE_CURRENT_SOURCE_DIR}/../vfs/Capabilities.ailang"
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_USB_CHECK_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/usb_session_check.ailang -o "${KANSO_USB_CHECK_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/usb_session_check.ailang
            UsbSession.ailang
            Util.ailang
            Syscalls.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_WRITE_CHECK_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/util_write_check.ailang -o "${KANSO_WRITE_CHECK_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/util_write_check.ailang
            Util.ailang
            Syscalls.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_PAD_CHECK_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/dev_pad_check.ailang -o "${KANSO_PAD_CHECK_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/dev_pad_check.ailang
            DeviceBroker.ailang
            Control.ailang
            FileTreeGate.ailang
            UsbSession.ailang
            Util.ailang
            Syscalls.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_CARDS_CHECK_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/dev_cards_check.ailang -o "${KANSO_CARDS_CHECK_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/dev_cards_check.ailang
            DeviceBroker.ailang
            Control.ailang
            FileTreeGate.ailang
            UsbSession.ailang
            Util.ailang
            Syscalls.ailang
        VERBATIM
    )
    add_custom_command(
        OUTPUT "${KANSO_FTPROBE_CHECK_BIN}"
        COMMAND /bin/sh "${KANSO_INIT_DIR}/ailangc.sh" "${AILANG_COMPILER}" tests/ftprobe_check.ailang -o "${KANSO_FTPROBE_CHECK_BIN}"
        WORKING_DIRECTORY "${KANSO_INIT_DIR}"
        DEPENDS
            tests/ftprobe_check.ailang
            FtProbe.ailang
            Util.ailang
            Syscalls.ailang
        VERBATIM
    )
    add_custom_target(kanso_init_bins ALL DEPENDS
        "${KANSO_INIT_BIN}" "${KANSO_SVC_BIN}" "${KANSO_STUB_BIN}" "${KANSO_BOOTSPLASH_BIN}" "${KANSO_LOGIN_BIN}" "${KANSO_ACCOUNTS_BIN}" "${KANSO_FTK_SERVE_BIN}" "${KANSO_FTSRV_SERVE_BIN}" "${KANSO_FTPROBE_CHECK_BIN}" "${KANSO_USB_CHECK_BIN}" "${KANSO_PAD_CHECK_BIN}" "${KANSO_WRITE_CHECK_BIN}" "${KANSO_CARDS_CHECK_BIN}")

    if(KANSO_BUILD_TESTS)
        add_test(
            NAME init_syscalls
            COMMAND "${CMAKE_SOURCE_DIR}/scripts/check_init_syscalls.sh")
        add_test(
            NAME init_lane
            COMMAND "${KANSO_INIT_DIR}/tests/run_init_tests.sh"
                    "${KANSO_INIT_BIN}" "${KANSO_SVC_BIN}" "${KANSO_STUB_BIN}")
        set_tests_properties(init_lane PROPERTIES
            TIMEOUT 180
            REQUIRED_FILES "${KANSO_INIT_BIN};${KANSO_SVC_BIN};${KANSO_STUB_BIN}")
        add_test(
            NAME init_ftk
            COMMAND "${KANSO_INIT_DIR}/tests/run_ftk_tests.sh" "${KANSO_FTK_SERVE_BIN}" "${KANSO_FTSRV_SERVE_BIN}"
                    $<TARGET_FILE:kanso-jailshare-check>
                    "${KANSO_ACCOUNTS_BIN}" $<TARGET_FILE:kanso-dev> $<TARGET_FILE:kanso-tools>)
        set_tests_properties(init_ftk PROPERTIES
            TIMEOUT 120
            REQUIRED_FILES "${KANSO_FTK_SERVE_BIN};${KANSO_FTSRV_SERVE_BIN}")
        add_test(
            NAME init_ftprobe
            COMMAND "${KANSO_INIT_DIR}/tests/run_ftprobe_check.sh" "${KANSO_FTPROBE_CHECK_BIN}")
        set_tests_properties(init_ftprobe PROPERTIES
            TIMEOUT 30
            REQUIRED_FILES "${KANSO_FTPROBE_CHECK_BIN}")
        add_test(NAME init_usb_session COMMAND "${KANSO_USB_CHECK_BIN}")
        set_tests_properties(init_usb_session PROPERTIES
            TIMEOUT 30
            REQUIRED_FILES "${KANSO_USB_CHECK_BIN}")
        add_test(NAME init_device_pads COMMAND "${KANSO_PAD_CHECK_BIN}")
        set_tests_properties(init_device_pads PROPERTIES
            TIMEOUT 30
            REQUIRED_FILES "${KANSO_PAD_CHECK_BIN}")
        add_test(NAME init_util_write COMMAND "${KANSO_WRITE_CHECK_BIN}")
        set_tests_properties(init_util_write PROPERTIES
            TIMEOUT 30
            REQUIRED_FILES "${KANSO_WRITE_CHECK_BIN}")
        add_test(NAME init_device_cards COMMAND "${KANSO_CARDS_CHECK_BIN}")
        set_tests_properties(init_device_cards PROPERTIES
            TIMEOUT 30
            REQUIRED_FILES "${KANSO_CARDS_CHECK_BIN}")
    endif()
else()
    message(STATUS "ailang.x not found at ${AILANG_COMPILER}; skipping Kanso init")
endif()

# kanso-home-setup in dev mode (kanso.dev) and without it.
if(KANSO_BUILD_TESTS)
    add_test(
        NAME init_home_setup
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/tests/home_setup_test.sh"
                "${CMAKE_SOURCE_DIR}/scripts/kanso-home-setup.sh")
endif()
