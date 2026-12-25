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
kanso_one_decoder(mp2 AV_CODEC_ID_MP2 "MP2")
kanso_one_decoder(aac AV_CODEC_ID_AAC "AAC")
kanso_one_decoder(ac3 AV_CODEC_ID_AC3 "AC-3")
kanso_one_decoder(eac3 AV_CODEC_ID_EAC3 "E-AC-3")
kanso_one_decoder(dts AV_CODEC_ID_DTS "DTS")
kanso_one_decoder(truehd AV_CODEC_ID_TRUEHD "TrueHD")
kanso_one_decoder(mlp AV_CODEC_ID_MLP "MLP")
kanso_one_decoder(vorbis AV_CODEC_ID_VORBIS "Vorbis")
kanso_one_decoder(opus AV_CODEC_ID_OPUS "Opus")
kanso_one_decoder(flac AV_CODEC_ID_FLAC "FLAC")
kanso_one_decoder(alac AV_CODEC_ID_ALAC "ALAC")
kanso_one_decoder(wavpack AV_CODEC_ID_WAVPACK "WavPack")
kanso_one_decoder(tta AV_CODEC_ID_TTA "TTA")
kanso_one_decoder(ape AV_CODEC_ID_APE "Monkey's Audio")
kanso_one_decoder(wmav1 AV_CODEC_ID_WMAV1 "WMA 1")
kanso_one_decoder(wmav2 AV_CODEC_ID_WMAV2 "WMA 2")
kanso_one_decoder(gsm AV_CODEC_ID_GSM "GSM")
kanso_one_decoder(gsm_ms AV_CODEC_ID_GSM_MS "GSM MS")
kanso_one_decoder(cook AV_CODEC_ID_COOK "RealAudio Cook")
kanso_one_decoder(sipr AV_CODEC_ID_SIPR "Sipro")
kanso_one_decoder(ra_144 AV_CODEC_ID_RA_144 "RealAudio 14.4")
kanso_one_decoder(ra_288 AV_CODEC_ID_RA_288 "RealAudio 28.8")
kanso_one_decoder(qdm2 AV_CODEC_ID_QDM2 "QDesign 2")
kanso_one_decoder(pcm_s16le AV_CODEC_ID_PCM_S16LE "PCM 16-bit")
kanso_one_decoder(pcm_s16be AV_CODEC_ID_PCM_S16BE "PCM 16-bit BE")
kanso_one_decoder(pcm_s8 AV_CODEC_ID_PCM_S8 "PCM signed 8-bit")
kanso_one_decoder(pcm_u8 AV_CODEC_ID_PCM_U8 "PCM 8-bit")
kanso_one_decoder(pcm_s24le AV_CODEC_ID_PCM_S24LE "PCM 24-bit")
kanso_one_decoder(pcm_s32le AV_CODEC_ID_PCM_S32LE "PCM 32-bit")
kanso_one_decoder(pcm_f32le AV_CODEC_ID_PCM_F32LE "PCM float")
kanso_one_decoder(pcm_mulaw AV_CODEC_ID_PCM_MULAW "PCM mu-law")
kanso_one_decoder(pcm_alaw AV_CODEC_ID_PCM_ALAW "PCM A-law")
kanso_one_decoder(adpcm_ms AV_CODEC_ID_ADPCM_MS "ADPCM MS")
kanso_one_decoder(adpcm_ima_wav AV_CODEC_ID_ADPCM_IMA_WAV "ADPCM IMA")
kanso_one_decoder(h264 AV_CODEC_ID_H264 "H.264")
kanso_one_decoder(hevc AV_CODEC_ID_HEVC "HEVC")
kanso_one_decoder(mpeg4 AV_CODEC_ID_MPEG4 "MPEG-4")
kanso_one_decoder(mpeg1video AV_CODEC_ID_MPEG1VIDEO "MPEG-1")
kanso_one_decoder(mpeg2video AV_CODEC_ID_MPEG2VIDEO "MPEG-2")
kanso_one_decoder(mjpeg AV_CODEC_ID_MJPEG "MJPEG")
kanso_one_decoder(h263 AV_CODEC_ID_H263 "H.263")
kanso_one_decoder(h263p AV_CODEC_ID_H263P "H.263+")
kanso_one_decoder(msmpeg4v1 AV_CODEC_ID_MSMPEG4V1 "MS MPEG-4 v1")
kanso_one_decoder(msmpeg4v2 AV_CODEC_ID_MSMPEG4V2 "MS MPEG-4 v2")
kanso_one_decoder(msmpeg4v3 AV_CODEC_ID_MSMPEG4V3 "MS MPEG-4 v3")
kanso_one_decoder(wmv1 AV_CODEC_ID_WMV1 "WMV1")
kanso_one_decoder(wmv2 AV_CODEC_ID_WMV2 "WMV2")
kanso_one_decoder(wmv3 AV_CODEC_ID_WMV3 "WMV3")
kanso_one_decoder(vc1 AV_CODEC_ID_VC1 "VC-1")
kanso_one_decoder(flv AV_CODEC_ID_FLV1 "Sorenson Spark")
kanso_one_decoder(vp8 AV_CODEC_ID_VP8 "VP8")
kanso_one_decoder(vp9 AV_CODEC_ID_VP9 "VP9")
kanso_one_decoder(vp6 AV_CODEC_ID_VP6 "VP6")
kanso_one_decoder(vp6f AV_CODEC_ID_VP6F "VP6F")
kanso_one_decoder(vp3 AV_CODEC_ID_VP3 "VP3")
kanso_one_decoder(av1 AV_CODEC_ID_AV1 "AV1")
kanso_one_decoder(theora AV_CODEC_ID_THEORA "Theora")
kanso_one_decoder(cinepak AV_CODEC_ID_CINEPAK "Cinepak")
kanso_one_decoder(msvideo1 AV_CODEC_ID_MSVIDEO1 "MS Video 1")
kanso_one_decoder(svq1 AV_CODEC_ID_SVQ1 "Sorenson Video 1")
kanso_one_decoder(svq3 AV_CODEC_ID_SVQ3 "Sorenson Video 3")
kanso_one_decoder(rv10 AV_CODEC_ID_RV10 "RealVideo 1")
kanso_one_decoder(rv20 AV_CODEC_ID_RV20 "RealVideo 2")
kanso_one_decoder(rv30 AV_CODEC_ID_RV30 "RealVideo 3")
kanso_one_decoder(rv40 AV_CODEC_ID_RV40 "RealVideo 4")
kanso_one_decoder(dvvideo AV_CODEC_ID_DVVIDEO "DV")
kanso_one_decoder(huffyuv AV_CODEC_ID_HUFFYUV "Huffyuv")
kanso_one_decoder(ffv1 AV_CODEC_ID_FFV1 "FFV1")
kanso_one_decoder(prores AV_CODEC_ID_PRORES "ProRes")
kanso_one_decoder(qtrle AV_CODEC_ID_QTRLE "QuickTime RLE")
kanso_one_decoder(rpza AV_CODEC_ID_RPZA "Apple RPZA")
kanso_one_decoder(png AV_CODEC_ID_PNG "PNG")
kanso_one_decoder(gif AV_CODEC_ID_GIF "GIF")

add_library(demux MODULE demux/Demux.cpp demux/Playlist.cpp)
kanso_addon(demux "${plugin_dir}" "demux")
target_link_libraries(demux PRIVATE
	kanso_be kanso_media_plugin kanso Threads::Threads
	${AVFORMAT_LIBRARIES} ${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES})

add_library(vorbis_encoder MODULE encode/VorbisEncoder.cpp)
kanso_addon(vorbis_encoder "${plugin_dir}" "vorbis_encoder")
target_link_libraries(vorbis_encoder PRIVATE
	kanso_be kanso_media_plugin kanso Threads::Threads
	${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES})

add_library(mjpeg_encoder MODULE encode/MjpegEncoder.cpp)
kanso_addon(mjpeg_encoder "${plugin_dir}" "mjpeg_encoder")
target_link_libraries(mjpeg_encoder PRIVATE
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
	decoder_mp3 decoder_mp2 decoder_aac decoder_ac3 decoder_eac3 decoder_dts
	decoder_truehd decoder_mlp decoder_vorbis decoder_opus decoder_flac
	decoder_alac decoder_wavpack decoder_tta decoder_ape decoder_wmav1
	decoder_wmav2 decoder_gsm decoder_gsm_ms decoder_cook decoder_sipr
	decoder_ra_144 decoder_ra_288 decoder_qdm2
	decoder_pcm_s16le decoder_pcm_s16be decoder_pcm_s8 decoder_pcm_u8
	decoder_pcm_s24le decoder_pcm_s32le decoder_pcm_f32le decoder_pcm_mulaw
	decoder_pcm_alaw decoder_adpcm_ms decoder_adpcm_ima_wav
	decoder_h264 decoder_hevc decoder_mpeg4 decoder_mpeg1video
	decoder_mpeg2video decoder_mjpeg decoder_h263 decoder_h263p
	decoder_msmpeg4v1 decoder_msmpeg4v2 decoder_msmpeg4v3
	decoder_wmv1 decoder_wmv2 decoder_wmv3 decoder_vc1 decoder_flv
	decoder_vp8 decoder_vp9 decoder_vp6 decoder_vp6f decoder_vp3 decoder_av1
	decoder_theora decoder_cinepak decoder_msvideo1 decoder_svq1 decoder_svq3
	decoder_rv10 decoder_rv20 decoder_rv30 decoder_rv40 decoder_dvvideo
	decoder_huffyuv decoder_ffv1 decoder_prores decoder_qtrle decoder_rpza
	decoder_png decoder_gif
	demux vorbis_encoder mjpeg_encoder au_reader raw_decoder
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
