# Finds PipeWire. Included by every CMakeLists that tests
# KANSO_AUDIO_PW_FOUND: the media kit is configured before KansoShared.cmake,
# and in a clean tree the variable was not set yet, so libmedia was built
# without sound.
find_package(PkgConfig REQUIRED)
set(_kanso_br_sysroot "$ENV{HOME}/kanso-br/host/x86_64-buildroot-linux-gnu/sysroot")
if(IS_DIRECTORY "${_kanso_br_sysroot}/usr/lib/pkgconfig")
	set(ENV{PKG_CONFIG_PATH}
		"${_kanso_br_sysroot}/usr/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
endif()
pkg_check_modules(KANSO_AUDIO_PW libpipewire-0.3)
if(KANSO_AUDIO_PW_FOUND
		AND IS_DIRECTORY "${_kanso_br_sysroot}/usr/include/pipewire-0.3")
	set(KANSO_AUDIO_PW_INCLUDE_DIRS
		"${_kanso_br_sysroot}/usr/include/pipewire-0.3"
		"${_kanso_br_sysroot}/usr/include/spa-0.2"
		CACHE INTERNAL "" FORCE)
	set(KANSO_AUDIO_PW_LIBRARY_DIRS
		"${_kanso_br_sysroot}/usr/lib"
		CACHE INTERNAL "" FORCE)
endif()
