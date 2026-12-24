add_library(kanso_media_server STATIC
	MediaServerApp.cpp
)
target_include_directories(kanso_media_server PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/kits/media
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/libkanso
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
)
kanso_configure_kit(kanso_media_server)

if(NOT KANSO_LINK_PROGRAMS)
	return()
endif()

add_executable(media_server main.cpp)
target_include_directories(media_server PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/libs/include/flat
)
kanso_add_resources(media_server media_server.rdef)

set(_presenter ${KANSO_SOURCE_DIR}/kits/media/presenter)
set(_media ${KANSO_SOURCE_DIR}/kits/media)
add_executable(media_presenter
	${_presenter}/PresenterApp.cpp
	${_presenter}/Engine.cpp
	${_presenter}/MixerNode.cpp
	${_presenter}/DeviceTimeSource.cpp
	${_presenter}/PipeWireBackend.cpp
	${_media}/tools/AlsaPeriod.cpp
)
target_include_directories(media_presenter PRIVATE
	${_presenter}
	${_media}
	${_media}/tools
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/libkanso
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
)
kanso_add_resources(media_presenter ${_presenter}/media_presenter.rdef)

add_executable(kanso-audio-policy
	AudioPolicy.cpp
	AudioGraph.cpp
	${_media}/AudioRoute.cpp
)
# Not libs/include/flat: its dirent.h has the Kanso layout, and this program
# reads /proc with glibc's readdir.
target_include_directories(kanso-audio-policy PRIVATE ${_media}
	${KANSO_SOURCE_DIR}/libs/include)
target_compile_features(kanso-audio-policy PRIVATE cxx_std_17)

add_executable(media_check media_check.cpp)
target_include_directories(media_check PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/media
)
target_compile_features(media_check PRIVATE cxx_std_17)

unset(_presenter)
unset(_media)
