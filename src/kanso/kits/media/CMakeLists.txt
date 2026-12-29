file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
# Plugin bases live in one shared library. Add-ons subclass them, and
# AddOnManager dynamic_casts the instance, so the app and the add-on must
# share one typeinfo. These files used to be inside the static archive.
list(FILTER SOURCES EXCLUDE REGEX
	".*/(MediaPlugin|DecoderPlugin|ReaderPlugin|WriterPlugin|EncoderPlugin|SourcePath)\\.cpp$")

add_library(kanso_media_plugin SHARED
	MediaPlugin.cpp
	DecoderPlugin.cpp
	ReaderPlugin.cpp
	WriterPlugin.cpp
	EncoderPlugin.cpp
	SourcePath.cpp
)
target_include_directories(kanso_media_plugin PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}
)
kanso_configure_kit(kanso_media_plugin)
set_target_properties(kanso_media_plugin PROPERTIES
	LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/kanso-lib"
	BUILD_RPATH "${CMAKE_BINARY_DIR}/src/kanso/libs/libkanso"
	INSTALL_RPATH "/usr/lib")
target_link_options(kanso_media_plugin PRIVATE "-Wl,-z,defs")
target_link_libraries(kanso_media_plugin PRIVATE kanso)

list(FILTER SOURCES EXCLUDE REGEX "/tests/")
list(FILTER SOURCES EXCLUDE REGEX "/tools/")
# The presenter executable owns the device. Its sources stay out of this
# archive so a sound library is not a link-probe dependency.
list(FILTER SOURCES EXCLUDE REGEX "/presenter/")
list(FILTER SOURCES EXCLUDE REGEX "SoundPlayNode\\.cpp$")
add_library(kanso_media STATIC ${SOURCES})
target_include_directories(kanso_media PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
	${KANSO_SOURCE_DIR}/libs/libkanso
)
kanso_configure_kit(kanso_media)
target_link_libraries(kanso_media PUBLIC kanso_interface kanso_media_plugin)
if(KANSO_AUDIO_PW_FOUND)
	target_compile_definitions(kanso_media PRIVATE KANSO_HAVE_PIPEWIRE)
	target_include_directories(kanso_media PRIVATE ${KANSO_AUDIO_PW_INCLUDE_DIRS})
	target_link_directories(kanso_media PUBLIC ${KANSO_AUDIO_PW_LIBRARY_DIRS})
	target_link_libraries(kanso_media PUBLIC ${KANSO_AUDIO_PW_LIBRARIES})
endif()

find_library(KANSO_ASOUND asound)
if(KANSO_ASOUND)
	add_executable(media_tone
		tools/media_tone.cpp
		tools/AlsaPeriod.cpp
		ConnectionRing.cpp
		MixPeriod.cpp
		WavPcm.cpp
		DeviceClock.cpp
	)
	target_include_directories(media_tone PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${CMAKE_CURRENT_SOURCE_DIR}/tools
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/libs/libkanso
	)
	target_link_libraries(media_tone PRIVATE ${KANSO_ASOUND} m)
	target_compile_options(media_tone PRIVATE -Wall -Wextra -Wno-multichar)
	set_target_properties(media_tone PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
	)
endif()

# Host playback worker. The guest image does not link libav yet, and a
# cross build must not pick up the host .pc files.
if(NOT CMAKE_CROSSCOMPILING)
	find_package(PkgConfig QUIET)
	if(PKG_CONFIG_FOUND)
		pkg_check_modules(KANSO_AV libavformat libavcodec libswresample
			libavutil)
	endif()
endif()
if(KANSO_AV_FOUND)
	add_executable(media_codec
		tools/media_codec.cpp
		ConnectionRing.cpp
	)
	target_include_directories(media_codec PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/libs/libkanso
		${KANSO_AV_INCLUDE_DIRS}
	)
	target_link_libraries(media_codec PRIVATE ${KANSO_AV_LIBRARIES} m)
	target_compile_options(media_codec PRIVATE -Wall -Wextra -Wno-multichar
		${KANSO_AV_CFLAGS_OTHER})
	set_target_properties(media_codec PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
	)
endif()
