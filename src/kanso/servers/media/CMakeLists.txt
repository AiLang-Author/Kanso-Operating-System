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
	${_presenter}/CaptureList.cpp
	${CMAKE_CURRENT_SOURCE_DIR}/camera/UsbIds.cpp
	${_media}/tools/AlsaPeriod.cpp
)
target_include_directories(media_presenter PRIVATE
	${_presenter}
	${_media}
	${CMAKE_CURRENT_SOURCE_DIR}/camera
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

# kanso-camera is not a BApplication. It does not take the catalog stub.
# libjpeg is the MJPEG decoder. Without it the service is not built.
find_package(JPEG QUIET)
if(JPEG_FOUND)
	set(KANSO_JPEG_LIBRARIES "${JPEG_LIBRARIES}" CACHE INTERNAL "")
	add_executable(kanso-camera
		camera/CameraMain.cpp
		camera/Capture.cpp
		camera/Identity.cpp
		camera/UsbIds.cpp
		${_media}/ServiceFd.cpp
	)
	target_include_directories(kanso-camera PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/camera
		${_media}
		${JPEG_INCLUDE_DIRS}
	)
	target_compile_features(kanso-camera PRIVATE cxx_std_17)
	target_compile_options(kanso-camera PRIVATE -Wall -Wextra)
	add_executable(kanso-camera-test
		camera/CameraTest.cpp
		${_media}/ServiceFd.cpp
	)
	target_include_directories(kanso-camera-test PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/camera
		${_media}
	)
	target_compile_features(kanso-camera-test PRIVATE cxx_std_17)
	target_compile_options(kanso-camera-test PRIVATE -Wall -Wextra)
else()
	message(STATUS "kanso-camera: libjpeg not found, camera service not built")
endif()

unset(_presenter)
unset(_media)
