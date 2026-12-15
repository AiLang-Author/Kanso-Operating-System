kanso_port_program(StyledEdit
    LIBS kanso_tracker_so kanso_translation_so
)
# The executable and the module exist only when programs are linked.
if(KANSO_LINK_PROGRAMS)
    kanso_package(
        NAME stylededit
        VERSION 1.0.0
        SUMMARY "StyledEdit"
        PROVIDES "stylededit = 1.0.0"
        REQUIRES "kanso_base >= 2026.4")
    kanso_package_file(PACKAGE stylededit TARGET kanso_bin_StyledEdit
        KIND RUNTIME DESTINATION usr/bin)
    kanso_package_file(PACKAGE stylededit TARGET StyledEdit
        KIND LIBRARY DESTINATION usr/lib/kanso/apps)
    kanso_package_symlink(PACKAGE stylededit
        LINK usr/share/kanso/apps/StyledEdit
        TARGET ../../../bin/StyledEdit)
    kanso_applet(PACKAGE stylededit
        SECTION "Applications"
        MENU_NAME "StyledEdit"
        EXEC /usr/bin/StyledEdit)
    kanso_package_build(PACKAGE stylededit
        RSRC "${CMAKE_BINARY_DIR}/rsrc/kanso_bin_StyledEdit.rsrc"
        RSRC_MEMBER usr/bin/StyledEdit)
endif()
