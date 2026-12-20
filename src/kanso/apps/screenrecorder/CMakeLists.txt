kanso_port_program(ScreenRecorder
    PACKAGE_SUMMARY "Record the screen to a video"
)
if(TARGET ScreenRecorder)
    target_link_libraries(ScreenRecorder PRIVATE jpeg)
    # cmake install drops the build RUNPATH. The guest linker finds the
    # module and libjpeg only through these $ORIGIN entries.
    set_target_properties(ScreenRecorder PROPERTIES
        INSTALL_RPATH "\$ORIGIN/../..")
    set_target_properties(kanso_bin_ScreenRecorder PROPERTIES
        INSTALL_RPATH "\$ORIGIN/../lib/kanso/apps")
endif()
