#pragma once

#include <MediaDefs.h>
#include <string.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

/* media_format.encoding stores the AVCodecID. Zero is the kit's wildcard,
 * so a decoder that publishes 0 matches every encoded stream. The id is
 * non-zero and different for each codec, which is what Matches() compares.
 * user_data_type 'AvFf' carries the AVSampleFormat or AVPixelFormat the
 * demuxer already knows, so negotiate does not have to guess.
 */

enum { kKansoFfmpegHint = 'AvFf' };

inline bool codec_is_video(int codec_id)
{
	switch (codec_id) {
		case AV_CODEC_ID_H264:
		case AV_CODEC_ID_HEVC:
		case AV_CODEC_ID_VP9:
		case AV_CODEC_ID_VP8:
		case AV_CODEC_ID_VP6:
		case AV_CODEC_ID_VP3:
		case AV_CODEC_ID_VP6F:
		case AV_CODEC_ID_AV1:
		case AV_CODEC_ID_MPEG4:
		case AV_CODEC_ID_MPEG2VIDEO:
		case AV_CODEC_ID_MPEG1VIDEO:
		case AV_CODEC_ID_MJPEG:
		case AV_CODEC_ID_H263:
		case AV_CODEC_ID_H263P:
		case AV_CODEC_ID_MSMPEG4V1:
		case AV_CODEC_ID_MSMPEG4V2:
		case AV_CODEC_ID_MSMPEG4V3:
		case AV_CODEC_ID_WMV1:
		case AV_CODEC_ID_WMV2:
		case AV_CODEC_ID_WMV3:
		case AV_CODEC_ID_VC1:
		case AV_CODEC_ID_FLV1:
		case AV_CODEC_ID_THEORA:
		case AV_CODEC_ID_CINEPAK:
		case AV_CODEC_ID_MSVIDEO1:
		case AV_CODEC_ID_SVQ1:
		case AV_CODEC_ID_SVQ3:
		case AV_CODEC_ID_RV10:
		case AV_CODEC_ID_RV20:
		case AV_CODEC_ID_RV30:
		case AV_CODEC_ID_RV40:
		case AV_CODEC_ID_DVVIDEO:
		case AV_CODEC_ID_HUFFYUV:
		case AV_CODEC_ID_FFV1:
		case AV_CODEC_ID_PRORES:
		case AV_CODEC_ID_QTRLE:
		case AV_CODEC_ID_RPZA:
		case AV_CODEC_ID_PNG:
		case AV_CODEC_ID_GIF:
			return true;
		default:
			return false;
	}
}

inline void format_bytes_clear(media_format* format)
{
	memset(format, 0, sizeof(*format));
}

inline void format_set_codec(media_format* format, int codec_id)
{
	format_bytes_clear(format);
	if (codec_is_video(codec_id)) {
		format->type = B_MEDIA_ENCODED_VIDEO;
		format->u.encoded_video.encoding =
			static_cast<media_encoded_video_format::video_encoding>(codec_id);
	} else {
		format->type = B_MEDIA_ENCODED_AUDIO;
		format->u.encoded_audio.encoding =
			static_cast<media_encoded_audio_format::audio_encoding>(codec_id);
	}
}

inline int format_codec_id(const media_format* format)
{
	if (format->type == B_MEDIA_ENCODED_VIDEO)
		return static_cast<int>(format->u.encoded_video.encoding);
	if (format->type == B_MEDIA_ENCODED_AUDIO)
		return static_cast<int>(format->u.encoded_audio.encoding);
	return 0;
}

inline void format_set_hint(media_format* format, int sample_or_pix_fmt)
{
	int32 value = sample_or_pix_fmt;
	format->user_data_type = kKansoFfmpegHint;
	memcpy(format->user_data, &value, sizeof(value));
}

inline int format_hint(const media_format* format)
{
	if (format->user_data_type != kKansoFfmpegHint)
		return -1;
	int32 value = -1;
	memcpy(&value, format->user_data, sizeof(value));
	return value;
}
