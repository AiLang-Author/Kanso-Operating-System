# Four ffmpeg pieces. Each add-on links one library: demux (libavformat),
# one decoder (libavcodec), resample (libswresample), scale (libswscale).
# avutil is the utility base those libraries already need. avfilter,
# avdevice and postproc are not linked.

find_package(PkgConfig)
if(NOT PKG_CONFIG_FOUND)
	message(STATUS "kanso media plugins: skipping, pkg-config not found")
	return()
endif()

pkg_check_modules(AVCODEC libavcodec)
pkg_check_modules(AVFORMAT libavformat)
pkg_check_modules(AVUTIL libavutil)
pkg_check_modules(SWRESAMPLE libswresample)
pkg_check_modules(SWSCALE libswscale)

if(NOT AVCODEC_FOUND OR NOT AVFORMAT_FOUND OR NOT AVUTIL_FOUND
		OR NOT SWRESAMPLE_FOUND OR NOT SWSCALE_FOUND)
	message(STATUS "kanso media plugins: skipping, ffmpeg libraries not found")
	return()
endif()

if(CMAKE_CROSSCOMPILING)
	if(NOT CMAKE_SYSROOT OR AVCODEC_INCLUDE_DIRS MATCHES "^/usr/")
		message(STATUS
			"kanso media plugins: skipping, cross pkg-config points at the host")
		return()
	endif()
endif()

find_package(Threads REQUIRED)

set(plugin_dir "${CMAKE_BINARY_DIR}/kanso-addons/media/plugins")
set(helper_dir "${CMAKE_BINARY_DIR}/kanso-addons/media/helpers")
set(ffmpeg_includes
	${AVCODEC_INCLUDE_DIRS}
	${AVFORMAT_INCLUDE_DIRS}
	${AVUTIL_INCLUDE_DIRS}
	${SWRESAMPLE_INCLUDE_DIRS}
	${SWSCALE_INCLUDE_DIRS})
set(plugin_includes
	${CMAKE_CURRENT_SOURCE_DIR}
	${CMAKE_CURRENT_SOURCE_DIR}/common
	${CMAKE_CURRENT_SOURCE_DIR}/decode
	${KANSO_SOURCE_DIR}/libs/include/flat
	${ffmpeg_includes})

function(kanso_addon target output_dir output_name)
	set_target_properties(${target} PROPERTIES
		PREFIX ""
		OUTPUT_NAME "${output_name}"
		SUFFIX ".so"
		LIBRARY_OUTPUT_DIRECTORY "${output_dir}")
	target_include_directories(${target} PRIVATE ${plugin_includes})
	kanso_configure_kit(${target})
	target_link_options(${target} PRIVATE "-Wl,-z,defs")
	set_property(TARGET ${target} APPEND PROPERTY BUILD_RPATH
		"${KANSO_LIB_DIR}"
		"${CMAKE_BINARY_DIR}/src/kanso/libs/libkanso")
	set_property(TARGET ${target} PROPERTY INSTALL_RPATH "/usr/lib")
endfunction()

add_library(kanso_codec_obj OBJECT
	common/HelperLoad.cpp
	common/DecodeLoop.cpp
	decode/DecoderAddOn.cpp)
target_include_directories(kanso_codec_obj PRIVATE ${plugin_includes})
kanso_configure_kit(kanso_codec_obj)
target_link_libraries(kanso_codec_obj PUBLIC Threads::Threads)

function(kanso_one_decoder short codec pretty)
	set(target "decoder_${short}")
	add_library(${target} MODULE decode/RegisterDecoder.cpp
		$<TARGET_OBJECTS:kanso_codec_obj>)
	target_compile_definitions(${target} PRIVATE
		"KANSO_CODEC_ID=${codec}"
		"KANSO_CODEC_SHORT=\"${short}\""
		"KANSO_CODEC_PRETTY=\"${pretty}\"")
	kanso_addon(${target} "${plugin_dir}" "${short}_decoder")
	target_link_libraries(${target} PRIVATE
		kanso_be kanso_media_plugin kanso Threads::Threads
		${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES})
endfunction()

kanso_one_decoder(mp3 AV_CODEC_ID_MP3 "MP3")
kanso_one_decoder(aac AV_CODEC_ID_AAC "AAC")
kanso_one_decoder(vorbis AV_CODEC_ID_VORBIS "Vorbis")
kanso_one_decoder(opus AV_CODEC_ID_OPUS "Opus")
kanso_one_decoder(flac AV_CODEC_ID_FLAC "FLAC")
kanso_one_decoder(pcm_s16le AV_CODEC_ID_PCM_S16LE "PCM 16-bit")
kanso_one_decoder(h264 AV_CODEC_ID_H264 "H.264")
kanso_one_decoder(hevc AV_CODEC_ID_HEVC "HEVC")
kanso_one_decoder(vp9 AV_CODEC_ID_VP9 "VP9")
kanso_one_decoder(av1 AV_CODEC_ID_AV1 "AV1")

add_library(demux MODULE demux/Demux.cpp)
kanso_addon(demux "${plugin_dir}" "demux")
target_link_libraries(demux PRIVATE
	kanso_be kanso_media_plugin kanso Threads::Threads
	${AVFORMAT_LIBRARIES} ${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES})

add_library(vorbis_encoder MODULE encode/VorbisEncoder.cpp)
kanso_addon(vorbis_encoder "${plugin_dir}" "vorbis_encoder")
target_link_libraries(vorbis_encoder PRIVATE
	kanso_be kanso_media_plugin kanso Threads::Threads
	${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES})

add_library(kanso_resample MODULE resample/Resample.cpp)
kanso_addon(kanso_resample "${helper_dir}" "libkanso_resample")
target_link_libraries(kanso_resample PRIVATE
	Threads::Threads ${SWRESAMPLE_LIBRARIES} ${AVUTIL_LIBRARIES})

add_library(kanso_scale MODULE scale/Scale.cpp)
kanso_addon(kanso_scale "${helper_dir}" "libkanso_scale")
target_link_libraries(kanso_scale PRIVATE
	Threads::Threads ${SWSCALE_LIBRARIES} ${AVUTIL_LIBRARIES})

add_library(au_reader MODULE au/AuReader.cpp)
kanso_addon(au_reader "${plugin_dir}" "au_reader")
target_link_libraries(au_reader PRIVATE kanso_be kanso_media_plugin kanso)

add_library(raw_decoder MODULE raw/RawDecoder.cpp)
kanso_addon(raw_decoder "${plugin_dir}" "raw_decoder")
target_link_libraries(raw_decoder PRIVATE kanso_be kanso_media_plugin kanso)

set(KANSO_MEDIA_PLUGINS
	decoder_mp3 decoder_aac decoder_vorbis decoder_opus decoder_flac
	decoder_pcm_s16le decoder_h264 decoder_hevc decoder_vp9 decoder_av1
	demux vorbis_encoder au_reader raw_decoder
	kanso_resample kanso_scale)

if(KANSO_BUILD_TESTS AND TARGET GTest::gtest_main)
	pkg_check_modules(CODEC_TEST_ICU REQUIRED IMPORTED_TARGET icu-uc icu-i18n)
	add_executable(codec_plugin_test tests/CodecPluginTest.cpp)
	target_include_directories(codec_plugin_test PRIVATE
		${plugin_includes}
		${KANSO_SOURCE_DIR}/kits/media)
	target_compile_definitions(codec_plugin_test PRIVATE
		"KANSO_PLUGIN_DIR=\"${plugin_dir}\""
		"KANSO_HELPER_DIR=\"${helper_dir}\""
		"KANSO_FIXTURE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/fixtures\"")
	target_link_libraries(codec_plugin_test PRIVATE
		-Wl,--start-group
		$<TARGET_FILE:kanso_media>
		$<TARGET_FILE:kanso_locale>
		-Wl,--end-group
		kanso_media_plugin
		kanso_be
		kanso
		PkgConfig::CODEC_TEST_ICU
		GTest::gtest_main
		Threads::Threads
		m)
	set_property(TARGET codec_plugin_test APPEND PROPERTY BUILD_RPATH
		"${KANSO_LIB_DIR}"
		"${CMAKE_BINARY_DIR}/src/kanso/libs/libkanso")
	kanso_configure_kit(codec_plugin_test)
	target_link_options(codec_plugin_test PRIVATE "-Wl,-z,defs")
	add_dependencies(codec_plugin_test ${KANSO_MEDIA_PLUGINS} kanso_media kanso_locale)
	gtest_discover_tests(codec_plugin_test
		DISCOVERY_MODE PRE_TEST
		PROPERTIES LABELS "media")
endif()
