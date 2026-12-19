kanso_port_program(PoorMan
    PACKAGE_NET yes
    LIBS crypt kanso_tracker_so
    RDEFS PoorMan.rdef
    DEFINES
        HAVE__PROGNAME=1
        HAVE_FCNTL_H=1
        HAVE_GRP_H=1
        HAVE_MEMORY_H=1
        HAVE_POLL_H=1
        HAVE_SYS_POLL_H=1
        TIME_WITH_SYS_TIME=1
        HAVE_DIRENT_H=1
        HAVE_STRERROR=1
        HAVE_WAITPID=1
        HAVE_VSNPRINTF=1
        HAVE_SETSID=1
        HAVE_ATOLL=1
        HAVE_UNISTD_H=1
        HAVE_GETPAGESIZE=1
        HAVE_MMAP=1
        HAVE_SELECT=1
        HAVE_POLL=1
        HAVE_TM_GMTOFF=1
        HAVE_SOCKLENT=1
        HAVE_INT64T=1
)

target_include_directories(kanso_port_PoorMan PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/libhttpd)
if(TARGET PoorMan)
    target_include_directories(PoorMan PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/libhttpd)
endif()
