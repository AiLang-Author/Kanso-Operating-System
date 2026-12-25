#include "../common/ChunkFlag.h"
#include "../common/CodecCompat.h"
#include "../common/CodecMap.h"

#include <EncoderPlugin.h>
#include <OS.h>

#include <new>
#include <stdio.h>
#include <string.h>

namespace {

bool
pix_listed(KansoCodec* codec, int fmt)
{
	if (codec->pix_fmts == NULL)
		return false;
	for (const enum AVPixelFormat* p = codec->pix_fmts;
		*p != AV_PIX_FMT_NONE; p++) {
		if (*p == fmt)
			return true;
	}
	return false;
}

// One I420 picture in, one MJPEG packet out. The packet time is the
// picture's CLOCK_MONOTONIC microseconds, the same clock DeviceClock
// calls real time, counted from the first frame of this encode.
class MjpegEncoder : public Encoder {
public:
	MjpegEncoder()
		:
		ctx(NULL),
		frame(NULL),
		packet(NULL),
		width(0),
		height(0),
		origin(-1),
		last_us(0)
	{
	}

	virtual ~MjpegEncoder()
	{
		if (packet != NULL)
			av_packet_free(&packet);
		if (frame != NULL)
			av_frame_free(&frame);
		if (ctx != NULL)
			avcodec_free_context(&ctx);
	}

	virtual status_t AcceptedFormat(const media_format* proposed,
		media_format* accepted)
	{
		if (proposed == NULL)
			return B_BAD_VALUE;
		if (proposed->type != 0 && proposed->type != B_MEDIA_RAW_VIDEO)
			return B_MEDIA_BAD_FORMAT;
		color_space cs = B_YUV420;
		int32 width = 0;
		int32 height = 0;
		float rate = 0;
		if (proposed->type == B_MEDIA_RAW_VIDEO) {
			cs = proposed->u.raw_video.display.format;
			width = proposed->u.raw_video.display.line_width;
			height = proposed->u.raw_video.display.line_count;
			rate = proposed->u.raw_video.field_rate;
			if (cs != 0 && cs != B_YUV420 && cs != B_YCbCr420)
				return B_MEDIA_BAD_FORMAT;
		}
		if (accepted == NULL)
			return B_OK;
		memset(accepted, 0, sizeof(*accepted));
		accepted->type = B_MEDIA_RAW_VIDEO;
		accepted->u.raw_video.field_rate = rate > 0 ? rate : 30;
		accepted->u.raw_video.display.format = B_YUV420;
		accepted->u.raw_video.display.line_width = width > 0 ? width : 1280;
		accepted->u.raw_video.display.line_count = height > 0 ? height : 720;
		accepted->u.raw_video.display.bytes_per_row =
			accepted->u.raw_video.display.line_width;
		return B_OK;
	}

	virtual status_t SetUp(const media_format* input)
	{
		if (input == NULL || input->type != B_MEDIA_RAW_VIDEO)
			return B_BAD_VALUE;
		color_space cs = input->u.raw_video.display.format;
		if (cs != B_YUV420 && cs != B_YCbCr420)
			return B_MEDIA_BAD_FORMAT;
		width = input->u.raw_video.display.line_width;
		height = input->u.raw_video.display.line_count;
		if (width < 2 || height < 2 || (width & 1) != 0 || (height & 1) != 0)
			return B_BAD_VALUE;
		KansoCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
		if (codec == NULL)
			return B_MEDIA_NO_HANDLER;
		ctx = avcodec_alloc_context3(codec);
		frame = av_frame_alloc();
		packet = av_packet_alloc();
		if (ctx == NULL || frame == NULL || packet == NULL)
			return B_NO_MEMORY;
		ctx->width = width;
		ctx->height = height;
		ctx->pix_fmt = pix_listed(codec, AV_PIX_FMT_YUVJ420P)
			? AV_PIX_FMT_YUVJ420P : AV_PIX_FMT_YUV420P;
		ctx->color_range = ctx->pix_fmt == AV_PIX_FMT_YUVJ420P
			? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
		ctx->time_base.num = 1;
		ctx->time_base.den = 1000000;
		ctx->framerate = av_make_q(30, 1);
		int err = avcodec_open2(ctx, codec, NULL);
		if (err < 0) {
			char text[128];
			av_strerror(err, text, sizeof(text));
			fprintf(stderr, "kanso mjpeg: open: %s\n", text);
			return B_ERROR;
		}
		return B_OK;
	}

	virtual status_t Encode(const void* buffer, int64 frameCount,
		media_encode_info* info)
	{
		if (ctx == NULL)
			return B_NO_INIT;
		if (frameCount <= 0 || buffer == NULL)
			return drain();
		const uint8_t* bytes = static_cast<const uint8_t*>(buffer);
		size_t plane = static_cast<size_t>(width) * static_cast<size_t>(height);
		for (int64_t n = 0; n < frameCount; n++) {
			status_t sent = send_picture(bytes, info);
			if (sent != B_OK)
				return sent;
			bytes += plane + plane / 2;
		}
		return B_OK;
	}

private:
	int64_t clock_us(const media_encode_info* info)
	{
		int64_t us = 0;
		if (info != NULL && info->start_time > 0)
			us = info->start_time;
		else
			us = system_time();
		if (origin < 0)
			origin = us;
		int64_t delta = us - origin;
		if (delta < last_us)
			delta = last_us;
		last_us = delta;
		return delta;
	}

	status_t send_picture(const uint8_t* i420, const media_encode_info* info)
	{
		av_frame_unref(frame);
		frame->format = ctx->pix_fmt;
		frame->width = width;
		frame->height = height;
		frame->pts = clock_us(info);
		if (av_frame_get_buffer(frame, 32) < 0)
			return B_NO_MEMORY;
		int w = width;
		int h = height;
		for (int y = 0; y < h; y++) {
			memcpy(frame->data[0] + static_cast<size_t>(y) * frame->linesize[0],
				i420 + static_cast<size_t>(y) * w, w);
		}
		const uint8_t* u = i420 + static_cast<size_t>(w) * h;
		int cw = w / 2;
		int ch = h / 2;
		for (int y = 0; y < ch; y++) {
			memcpy(frame->data[1] + static_cast<size_t>(y) * frame->linesize[1],
				u + static_cast<size_t>(y) * cw, cw);
		}
		const uint8_t* v = u + static_cast<size_t>(cw) * ch;
		for (int y = 0; y < ch; y++) {
			memcpy(frame->data[2] + static_cast<size_t>(y) * frame->linesize[2],
				v + static_cast<size_t>(y) * cw, cw);
		}
		int err = avcodec_send_frame(ctx, frame);
		if (err < 0)
			return B_ERROR;
		return receive_packets();
	}

	status_t drain()
	{
		int err = avcodec_send_frame(ctx, NULL);
		if (err < 0 && err != AVERROR_EOF)
			return B_ERROR;
		return receive_packets();
	}

	status_t receive_packets()
	{
		for (;;) {
			int err = avcodec_receive_packet(ctx, packet);
			if (err == AVERROR(EAGAIN) || err == AVERROR_EOF)
				return B_OK;
			if (err < 0)
				return B_ERROR;
			alignas(media_encode_info) unsigned char raw[sizeof(media_encode_info)];
			memset(raw, 0, sizeof(raw));
			media_encode_info* out = reinterpret_cast<media_encode_info*>(raw);
			int64_t pts = packet->pts == AV_NOPTS_VALUE ? 0 : packet->pts;
			out->start_time = pts * 1000000LL * ctx->time_base.num
				/ ctx->time_base.den;
			out->flags = B_MEDIA_KEY_FRAME;
			status_t wrote = WriteChunk(packet->data, packet->size, out);
			av_packet_unref(packet);
			if (wrote != B_OK)
				return wrote;
		}
	}

	AVCodecContext* ctx;
	AVFrame* frame;
	AVPacket* packet;
	int width;
	int height;
	int64_t origin;
	int64_t last_us;
};

class MjpegPlugin : public EncoderPlugin {
public:
	virtual Encoder* NewEncoder(const media_codec_info& codecInfo)
	{
		if (codecInfo.sub_id != 0 && codecInfo.sub_id != AV_CODEC_ID_MJPEG)
			return NULL;
		return new(std::nothrow) MjpegEncoder();
	}

	virtual Encoder* NewEncoder(const media_format& format)
	{
		if (format.type != B_MEDIA_ENCODED_VIDEO)
			return NULL;
		if (format.u.encoded_video.encoding != 0
			&& format.u.encoded_video.encoding !=
				static_cast<media_encoded_video_format::video_encoding>(
					AV_CODEC_ID_MJPEG)) {
			return NULL;
		}
		return new(std::nothrow) MjpegEncoder();
	}

	virtual status_t RegisterNextEncoder(int32* cookie,
		media_codec_info* codecInfo, media_format_family* formatFamily,
		media_format* inputFormat, media_format* outputFormat)
	{
		if (*cookie != 0)
			return B_BAD_INDEX;
		*cookie = 1;
		memset(codecInfo, 0, sizeof(*codecInfo));
		snprintf(codecInfo->pretty_name, sizeof(codecInfo->pretty_name),
			"MJPEG");
		snprintf(codecInfo->short_name, sizeof(codecInfo->short_name), "mjpeg");
		codecInfo->sub_id = AV_CODEC_ID_MJPEG;
		*formatFamily = B_ANY_FORMAT_FAMILY;
		format_bytes_clear(inputFormat);
		inputFormat->type = B_MEDIA_RAW_VIDEO;
		inputFormat->u.raw_video.display.format = B_YUV420;
		format_set_codec(outputFormat, AV_CODEC_ID_MJPEG);
		return B_OK;
	}
};

}

extern "C" __attribute__((visibility("default")))
MediaPlugin* instantiate_plugin()
{
	return new(std::nothrow) MjpegPlugin();
}
