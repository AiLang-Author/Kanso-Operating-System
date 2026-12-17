#include "DecodeLoop.h"

#include "CodecCompat.h"
#include "CodecMap.h"
#include "HelperLoad.h"

#include <Errors.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include <vector>

namespace {

int bytes_per_sample(int sample_fmt)
{
	switch (sample_fmt) {
		case AV_SAMPLE_FMT_U8:
		case AV_SAMPLE_FMT_U8P:
			return 1;
		case AV_SAMPLE_FMT_S16:
		case AV_SAMPLE_FMT_S16P:
			return 2;
		case AV_SAMPLE_FMT_S32:
		case AV_SAMPLE_FMT_S32P:
		case AV_SAMPLE_FMT_FLT:
		case AV_SAMPLE_FMT_FLTP:
			return 4;
		default:
			return 0;
	}
}

bool planar(int sample_fmt)
{
	return sample_fmt == AV_SAMPLE_FMT_U8P || sample_fmt == AV_SAMPLE_FMT_S16P
		|| sample_fmt == AV_SAMPLE_FMT_S32P || sample_fmt == AV_SAMPLE_FMT_FLTP;
}

int packed_of(int sample_fmt)
{
	switch (sample_fmt) {
		case AV_SAMPLE_FMT_U8:
		case AV_SAMPLE_FMT_U8P:
			return AV_SAMPLE_FMT_U8;
		case AV_SAMPLE_FMT_S16:
		case AV_SAMPLE_FMT_S16P:
			return AV_SAMPLE_FMT_S16;
		case AV_SAMPLE_FMT_S32:
		case AV_SAMPLE_FMT_S32P:
			return AV_SAMPLE_FMT_S32;
		case AV_SAMPLE_FMT_FLT:
		case AV_SAMPLE_FMT_FLTP:
			return AV_SAMPLE_FMT_FLT;
		default:
			return -1;
	}
}

uint32 kanso_of(int packed_fmt)
{
	switch (packed_fmt) {
		case AV_SAMPLE_FMT_S16:
			return media_raw_audio_format::B_AUDIO_SHORT;
		case AV_SAMPLE_FMT_S32:
			return media_raw_audio_format::B_AUDIO_INT;
		case AV_SAMPLE_FMT_FLT:
			return media_raw_audio_format::B_AUDIO_FLOAT;
		case AV_SAMPLE_FMT_U8:
			return media_raw_audio_format::B_AUDIO_UCHAR;
		default:
			return 0;
	}
}

int av_of_kanso(uint32 format)
{
	switch (format) {
		case media_raw_audio_format::B_AUDIO_SHORT:
			return AV_SAMPLE_FMT_S16;
		case media_raw_audio_format::B_AUDIO_INT:
			return AV_SAMPLE_FMT_S32;
		case media_raw_audio_format::B_AUDIO_FLOAT:
			return AV_SAMPLE_FMT_FLT;
		case media_raw_audio_format::B_AUDIO_UCHAR:
			return AV_SAMPLE_FMT_U8;
		default:
			return -1;
	}
}

bool yuv420(int pix_fmt)
{
	return pix_fmt == AV_PIX_FMT_YUV420P || pix_fmt == AV_PIX_FMT_YUVJ420P;
}

void pack_audio(const AVFrame* frame, int sample_fmt, std::vector<uint8_t>* out)
{
	int channels = kanso_frame_channels(frame);
	int samples = frame->nb_samples;
	int bps = bytes_per_sample(sample_fmt);
	if (channels < 1 || samples < 1 || bps < 1)
		return;
	size_t bytes = static_cast<size_t>(samples) * channels * bps;
	size_t at = out->size();
	out->resize(at + bytes);
	uint8_t* dst = out->data() + at;
	if (!planar(sample_fmt)) {
		memcpy(dst, frame->data[0], bytes);
		return;
	}
	for (int i = 0; i < samples; i++) {
		for (int c = 0; c < channels; c++) {
			const uint8_t* src = frame->data[c] + static_cast<size_t>(i) * bps;
			memcpy(dst, src, bps);
			dst += bps;
		}
	}
}

void copy_i420(const AVFrame* frame, uint8_t* dst)
{
	int w = frame->width;
	int h = frame->height;
	for (int y = 0; y < h; y++) {
		memcpy(dst + static_cast<size_t>(y) * w,
			frame->data[0] + static_cast<size_t>(y) * frame->linesize[0], w);
	}
	uint8_t* u = dst + static_cast<size_t>(w) * h;
	int cw = w / 2;
	int ch = h / 2;
	for (int y = 0; y < ch; y++) {
		memcpy(u + static_cast<size_t>(y) * cw,
			frame->data[1] + static_cast<size_t>(y) * frame->linesize[1], cw);
	}
	uint8_t* v = u + static_cast<size_t>(cw) * ch;
	for (int y = 0; y < ch; y++) {
		memcpy(v + static_cast<size_t>(y) * cw,
			frame->data[2] + static_cast<size_t>(y) * frame->linesize[2], cw);
	}
}

}

struct DecodeLoop {
	AVCodecContext* ctx = NULL;
	AVFrame* frame = NULL;
	AVPacket* packet = NULL;
	int codec_id = 0;
	bool video = false;
	bool negotiated = false;
	bool draining = false;
	int native_rate = 0;
	int native_channels = 0;
	int native_fmt = -1;
	int out_rate = 0;
	int out_channels = 0;
	int out_fmt = -1;
	bool use_resample = false;
	void* swr = NULL;
	std::vector<uint8_t> pending;
	size_t pending_off = 0;
	int64_t samples_out = 0;
	int native_w = 0;
	int native_h = 0;
	float field_rate = 0;
	int native_pix = AV_PIX_FMT_NONE;
	int out_w = 0;
	int out_h = 0;
	color_space out_cs = B_NO_COLOR_SPACE;
	bool use_scale = false;
	void* sws = NULL;
	int sws_src_fmt = AV_PIX_FMT_NONE;
};

static void log_av(const char* what, int err)
{
	char text[128];
	av_strerror(err, text, sizeof(text));
	fprintf(stderr, "kanso codec: %s: %s\n", what, text);
}

DecodeLoop* decode_loop_open(int codec_id, const media_format* encoded,
	const void* extra, size_t extra_size, status_t* error)
{
	*error = B_OK;
	auto* codec = avcodec_find_decoder(static_cast<AVCodecID>(codec_id));
	if (codec == NULL) {
		*error = B_MEDIA_NO_HANDLER;
		return NULL;
	}
	DecodeLoop* loop = new(std::nothrow) DecodeLoop();
	if (loop == NULL) {
		*error = B_NO_MEMORY;
		return NULL;
	}
	loop->codec_id = codec_id;
	loop->video = codec_is_video(codec_id);
	loop->ctx = avcodec_alloc_context3(codec);
	loop->frame = av_frame_alloc();
	loop->packet = av_packet_alloc();
	if (loop->ctx == NULL || loop->frame == NULL || loop->packet == NULL) {
		decode_loop_close(loop);
		*error = B_NO_MEMORY;
		return NULL;
	}
	loop->ctx->pkt_timebase.num = 1;
	loop->ctx->pkt_timebase.den = 1000000;
	loop->ctx->thread_count = 1;
	loop->ctx->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
	if (loop->video) {
		loop->native_w = encoded->u.encoded_video.output.display.line_width;
		loop->native_h = encoded->u.encoded_video.output.display.line_count;
		loop->field_rate = encoded->u.encoded_video.output.field_rate;
		loop->ctx->width = loop->native_w;
		loop->ctx->height = loop->native_h;
		int hint = format_hint(encoded);
		loop->native_pix = hint >= 0 ? hint : AV_PIX_FMT_YUV420P;
		loop->ctx->pix_fmt = static_cast<AVPixelFormat>(loop->native_pix);
	} else {
		loop->native_rate = encoded->u.encoded_audio.output.frame_rate;
		loop->native_channels = encoded->u.encoded_audio.output.channel_count;
		if (loop->native_rate > 0)
			loop->ctx->sample_rate = loop->native_rate;
		if (loop->native_channels > 0)
			kanso_set_ctx_channels(loop->ctx, loop->native_channels);
		int hint = format_hint(encoded);
		if (hint >= 0)
			loop->native_fmt = hint;
	}
	if (extra_size > 0 && extra != NULL) {
		loop->ctx->extradata = static_cast<uint8_t*>(
			av_mallocz(extra_size + AV_INPUT_BUFFER_PADDING_SIZE));
		if (loop->ctx->extradata == NULL) {
			decode_loop_close(loop);
			*error = B_NO_MEMORY;
			return NULL;
		}
		memcpy(loop->ctx->extradata, extra, extra_size);
		loop->ctx->extradata_size = static_cast<int>(extra_size);
	}
	int err = avcodec_open2(loop->ctx, codec, NULL);
	if (err < 0) {
		log_av("open decoder", err);
		decode_loop_close(loop);
		*error = B_ERROR;
		return NULL;
	}
	if (!loop->video) {
		if (loop->ctx->sample_rate > 0)
			loop->native_rate = loop->ctx->sample_rate;
		if (kanso_ctx_channels(loop->ctx) > 0)
			loop->native_channels = kanso_ctx_channels(loop->ctx);
		if (loop->ctx->sample_fmt != AV_SAMPLE_FMT_NONE)
			loop->native_fmt = loop->ctx->sample_fmt;
	} else {
		if (loop->ctx->width > 0)
			loop->native_w = loop->ctx->width;
		if (loop->ctx->height > 0)
			loop->native_h = loop->ctx->height;
		if (loop->ctx->pix_fmt != AV_PIX_FMT_NONE)
			loop->native_pix = loop->ctx->pix_fmt;
	}
	return loop;
}

void decode_loop_close(DecodeLoop* loop)
{
	if (loop == NULL)
		return;
	if (loop->swr != NULL && kanso_resample_close_fn() != NULL)
		kanso_resample_close_fn()(loop->swr);
	if (loop->sws != NULL && kanso_scale_close_fn() != NULL)
		kanso_scale_close_fn()(loop->sws);
	if (loop->packet != NULL)
		av_packet_free(&loop->packet);
	if (loop->frame != NULL)
		av_frame_free(&loop->frame);
	if (loop->ctx != NULL)
		avcodec_free_context(&loop->ctx);
	delete loop;
}

static status_t open_resample(DecodeLoop* loop)
{
	KansoResampleOpenFn open = kanso_resample_open_fn();
	if (open == NULL)
		return B_MEDIA_NO_HANDLER;
	ResampleOpen request;
	request.in_rate = loop->native_rate;
	request.out_rate = loop->out_rate;
	request.in_channels = loop->native_channels;
	request.out_channels = loop->out_channels;
	request.in_fmt = loop->native_fmt;
	request.out_fmt = loop->out_fmt;
	loop->swr = open(&request);
	if (loop->swr == NULL)
		return B_ERROR;
	return B_OK;
}

status_t decode_loop_negotiate(DecodeLoop* loop, media_format* decoded)
{
	if (loop == NULL || decoded == NULL)
		return B_BAD_VALUE;
	if (loop->video) {
		color_space want = decoded->type == B_MEDIA_RAW_VIDEO
			? decoded->u.raw_video.display.format
			: B_NO_COLOR_SPACE;
		uint32 want_w = decoded->type == B_MEDIA_RAW_VIDEO
			? decoded->u.raw_video.display.line_width : 0;
		uint32 want_h = decoded->type == B_MEDIA_RAW_VIDEO
			? decoded->u.raw_video.display.line_count : 0;
		if (want_w == 0)
			want_w = loop->native_w;
		if (want_h == 0)
			want_h = loop->native_h;
		bool native_i420 = yuv420(loop->native_pix);
		if (want == B_NO_COLOR_SPACE)
			want = native_i420 ? B_YUV420 : B_RGB32;
		bool same_size = static_cast<int>(want_w) == loop->native_w
			&& static_cast<int>(want_h) == loop->native_h;
		bool copy_i420 = same_size && want == B_YUV420 && native_i420;
		bool copy_bgra = same_size && want == B_RGB32
			&& loop->native_pix == AV_PIX_FMT_BGRA;
		if (!copy_i420 && !copy_bgra)
			want = B_RGB32;
		// A zero rate makes MediaPlayer fall back to 25 fps. A 10 fps
		// file then runs out of pictures early and the last frame stays
		// up while audio continues.
		float rate = loop->field_rate;
		if (decoded->type == B_MEDIA_RAW_VIDEO
			&& decoded->u.raw_video.field_rate > 0)
			rate = decoded->u.raw_video.field_rate;
		loop->out_w = want_w;
		loop->out_h = want_h;
		loop->out_cs = want;
		loop->use_scale = !copy_i420 && !(same_size && want == B_RGB32
			&& loop->native_pix == AV_PIX_FMT_BGRA);
		format_bytes_clear(decoded);
		decoded->type = B_MEDIA_RAW_VIDEO;
		decoded->u.raw_video.field_rate = rate;
		decoded->u.raw_video.interlace = 1;
		decoded->u.raw_video.last_active = want_h > 0 ? want_h - 1 : 0;
		decoded->u.raw_video.orientation = B_VIDEO_TOP_LEFT_RIGHT;
		decoded->u.raw_video.pixel_width_aspect = 1;
		decoded->u.raw_video.pixel_height_aspect = 1;
		decoded->u.raw_video.display.format = want;
		decoded->u.raw_video.display.line_width = want_w;
		decoded->u.raw_video.display.line_count = want_h;
		decoded->u.raw_video.display.bytes_per_row = want == B_RGB32
			? want_w * 4 : want_w;
		loop->negotiated = want_w > 0 && want_h > 0;
		return loop->negotiated ? B_OK : B_ERROR;
	}

	float want_rate = decoded->type == B_MEDIA_RAW_AUDIO
		? decoded->u.raw_audio.frame_rate : 0;
	uint32 want_ch = decoded->type == B_MEDIA_RAW_AUDIO
		? decoded->u.raw_audio.channel_count : 0;
	uint32 want_kanso = decoded->type == B_MEDIA_RAW_AUDIO
		? decoded->u.raw_audio.format : 0;
	if (want_rate == 0)
		want_rate = loop->native_rate;
	if (want_ch == 0)
		want_ch = loop->native_channels;
	int packed = packed_of(loop->native_fmt);
	if (want_kanso == 0)
		want_kanso = kanso_of(packed);
	int want_av = av_of_kanso(want_kanso);
	if (want_av < 0 || want_rate < 1 || want_ch < 1 || loop->native_rate < 1
		|| loop->native_channels < 1 || loop->native_fmt < 0) {
		return B_ERROR;
	}
	loop->out_rate = static_cast<int>(want_rate + 0.5f);
	loop->out_channels = want_ch;
	loop->out_fmt = want_av;
	bool same_layout = loop->out_rate == loop->native_rate
		&& loop->out_channels == loop->native_channels
		&& packed_of(loop->native_fmt) == loop->out_fmt;
	loop->use_resample = !same_layout;
	if (loop->use_resample) {
		status_t opened = open_resample(loop);
		if (opened != B_OK)
			return opened;
	}
	int bps = bytes_per_sample(loop->out_fmt);
	format_bytes_clear(decoded);
	decoded->type = B_MEDIA_RAW_AUDIO;
	decoded->u.raw_audio.frame_rate = loop->out_rate;
	decoded->u.raw_audio.channel_count = loop->out_channels;
	decoded->u.raw_audio.format = want_kanso;
	decoded->u.raw_audio.byte_order = B_MEDIA_LITTLE_ENDIAN;
	decoded->u.raw_audio.buffer_size =
		4096 * loop->out_channels * static_cast<size_t>(bps);
	loop->negotiated = true;
	return B_OK;
}

status_t decode_loop_seek(DecodeLoop* loop)
{
	if (loop == NULL || loop->ctx == NULL)
		return B_NO_INIT;
	avcodec_flush_buffers(loop->ctx);
	loop->pending.clear();
	loop->pending_off = 0;
	loop->draining = false;
	loop->samples_out = 0;
	return B_OK;
}

static int pull_frame(DecodeLoop* loop, Decoder* decoder)
{
	for (;;) {
		int received = avcodec_receive_frame(loop->ctx, loop->frame);
		if (received == 0)
			return 1;
		if (received != AVERROR(EAGAIN) && received != AVERROR_EOF) {
			log_av("receive frame", received);
			return -1;
		}
		if (loop->draining)
			return 0;
		const void* data = NULL;
		size_t size = 0;
		media_header header;
		memset(&header, 0, sizeof(header));
		status_t status = decoder->GetNextChunk(&data, &size, &header);
		if (status == B_LAST_BUFFER_ERROR) {
			avcodec_send_packet(loop->ctx, NULL);
			loop->draining = true;
			continue;
		}
		if (status != B_OK || data == NULL)
			return -1;
		av_packet_unref(loop->packet);
		if (av_new_packet(loop->packet, static_cast<int>(size)) < 0)
			return -1;
		memcpy(loop->packet->data, data, size);
		loop->packet->pts = header.start_time;
		uint32 flags = loop->video
			? header.u.encoded_video.field_flags
			: header.u.encoded_audio.buffer_flags;
		if ((flags & B_MEDIA_KEY_FRAME) != 0)
			loop->packet->flags |= AV_PKT_FLAG_KEY;
		int sent = avcodec_send_packet(loop->ctx, loop->packet);
		if (sent < 0 && sent != AVERROR(EAGAIN)) {
			log_av("send packet", sent);
			return -1;
		}
	}
}

static status_t append_audio(DecodeLoop* loop)
{
	if (loop->native_fmt < 0 && loop->frame->format >= 0)
		loop->native_fmt = loop->frame->format;
	if (loop->use_resample) {
		if (loop->swr == NULL) {
			status_t opened = open_resample(loop);
			if (opened != B_OK)
				return opened;
		}
		KansoResampleConvertFn convert = kanso_resample_convert_fn();
		if (convert == NULL)
			return B_MEDIA_NO_HANDLER;
		int channels = kanso_frame_channels(loop->frame);
		int in_frames = loop->frame->nb_samples;
		int capacity = in_frames * loop->out_rate / loop->native_rate + 64;
		int bps = bytes_per_sample(loop->out_fmt);
		std::vector<uint8_t> converted(
			static_cast<size_t>(capacity) * loop->out_channels * bps);
		const uint8_t* planes[8];
		for (int i = 0; i < 8; i++)
			planes[i] = loop->frame->data[i];
		int got = 0;
		if (convert(loop->swr, planes, in_frames, converted.data(), capacity,
				&got) != 0) {
			return B_ERROR;
		}
		(void)channels;
		size_t bytes = static_cast<size_t>(got) * loop->out_channels * bps;
		loop->pending.insert(loop->pending.end(), converted.begin(),
			converted.begin() + bytes);
		return B_OK;
	}
	pack_audio(loop->frame, loop->native_fmt, &loop->pending);
	return B_OK;
}

static status_t flush_resample(DecodeLoop* loop)
{
	if (!loop->use_resample || loop->swr == NULL)
		return B_OK;
	KansoResampleConvertFn convert = kanso_resample_convert_fn();
	if (convert == NULL)
		return B_MEDIA_NO_HANDLER;
	int bps = bytes_per_sample(loop->out_fmt);
	int capacity = 8192;
	std::vector<uint8_t> converted(
		static_cast<size_t>(capacity) * loop->out_channels * bps);
	for (;;) {
		int got = 0;
		if (convert(loop->swr, NULL, 0, converted.data(), capacity, &got) != 0)
			return B_ERROR;
		if (got <= 0)
			return B_OK;
		size_t bytes = static_cast<size_t>(got) * loop->out_channels * bps;
		loop->pending.insert(loop->pending.end(), converted.begin(),
			converted.begin() + bytes);
		if (got < capacity)
			return B_OK;
	}
}

static status_t write_video(DecodeLoop* loop, void* buffer, media_header* header)
{
	if (loop->frame->width > 0)
		loop->native_w = loop->frame->width;
	if (loop->frame->height > 0)
		loop->native_h = loop->frame->height;
	if (loop->frame->format >= 0)
		loop->native_pix = loop->frame->format;
	size_t bytes = 0;
	if (!loop->use_scale && loop->out_cs == B_YUV420) {
		copy_i420(loop->frame, static_cast<uint8_t*>(buffer));
		bytes = static_cast<size_t>(loop->out_w) * loop->out_h * 3 / 2;
	} else if (!loop->use_scale && loop->out_cs == B_RGB32) {
		int stride = loop->frame->linesize[0];
		uint8_t* dst = static_cast<uint8_t*>(buffer);
		for (int y = 0; y < loop->out_h; y++) {
			memcpy(dst + static_cast<size_t>(y) * loop->out_w * 4,
				loop->frame->data[0] + static_cast<size_t>(y) * stride,
				static_cast<size_t>(loop->out_w) * 4);
		}
		bytes = static_cast<size_t>(loop->out_w) * loop->out_h * 4;
	} else {
		if (loop->sws == NULL || loop->sws_src_fmt != loop->native_pix) {
			if (loop->sws != NULL && kanso_scale_close_fn() != NULL)
				kanso_scale_close_fn()(loop->sws);
			KansoScaleOpenFn open = kanso_scale_open_fn();
			if (open == NULL)
				return B_MEDIA_NO_HANDLER;
			ScaleOpen request;
			request.src_w = loop->native_w;
			request.src_h = loop->native_h;
			request.src_fmt = loop->native_pix;
			request.dst_w = loop->out_w;
			request.dst_h = loop->out_h;
			request.dst_fmt = AV_PIX_FMT_BGRA;
			loop->sws = open(&request);
			loop->sws_src_fmt = loop->native_pix;
			if (loop->sws == NULL)
				return B_ERROR;
		}
		KansoScaleConvertFn convert = kanso_scale_convert_fn();
		if (convert == NULL)
			return B_MEDIA_NO_HANDLER;
		const uint8_t* planes[4];
		int stride[4];
		for (int i = 0; i < 4; i++) {
			planes[i] = loop->frame->data[i];
			stride[i] = loop->frame->linesize[i];
		}
		int row = loop->out_w * 4;
		if (convert(loop->sws, planes, stride, static_cast<uint8_t*>(buffer),
				row) != 0) {
			return B_ERROR;
		}
		bytes = static_cast<size_t>(row) * loop->out_h;
	}
	memset(header, 0, sizeof(*header));
	header->type = B_MEDIA_RAW_VIDEO;
	header->size_used = bytes;
	if (loop->frame->best_effort_timestamp != AV_NOPTS_VALUE)
		header->start_time = loop->frame->best_effort_timestamp;
	header->u.raw_video.display_line_width = loop->out_w;
	header->u.raw_video.display_line_count = loop->out_h;
	header->u.raw_video.bytes_per_row = loop->out_cs == B_RGB32
		? loop->out_w * 4 : loop->out_w;
	header->u.raw_video.first_active_line = 0;
	header->u.raw_video.line_count = loop->out_h;
	return B_OK;
}

status_t decode_loop_pull(DecodeLoop* loop, Decoder* decoder, void* buffer,
	int64* frame_count, media_header* header)
{
	if (loop == NULL || !loop->negotiated || decoder == NULL
		|| buffer == NULL || frame_count == NULL || header == NULL) {
		return B_BAD_VALUE;
	}
	if (loop->video) {
		if (*frame_count < 1)
			return B_BAD_VALUE;
		int pulled = pull_frame(loop, decoder);
		if (pulled < 0)
			return B_ERROR;
		if (pulled == 0) {
			*frame_count = 0;
			return B_LAST_BUFFER_ERROR;
		}
		status_t wrote = write_video(loop, buffer, header);
		if (wrote != B_OK)
			return wrote;
		*frame_count = 1;
		return B_OK;
	}

	int bps = bytes_per_sample(loop->out_fmt);
	size_t frame_bytes = static_cast<size_t>(loop->out_channels) * bps;
	if (frame_bytes == 0 || *frame_count < 1)
		return B_BAD_VALUE;
	int64 want = *frame_count;
	int guard = 0;
	while (static_cast<int64>((loop->pending.size() - loop->pending_off)
			/ frame_bytes) < want) {
		if (++guard > 100000)
			return B_ERROR;
		int pulled = pull_frame(loop, decoder);
		if (pulled < 0)
			return B_ERROR;
		if (pulled == 0) {
			status_t flushed = flush_resample(loop);
			if (flushed != B_OK)
				return flushed;
			break;
		}
		status_t appended = append_audio(loop);
		av_frame_unref(loop->frame);
		if (appended != B_OK)
			return appended;
	}
	size_t have = (loop->pending.size() - loop->pending_off) / frame_bytes;
	if (have == 0) {
		*frame_count = 0;
		return B_LAST_BUFFER_ERROR;
	}
	int64 give = want < static_cast<int64>(have) ? want : static_cast<int64>(have);
	size_t bytes = static_cast<size_t>(give) * frame_bytes;
	memcpy(buffer, loop->pending.data() + loop->pending_off, bytes);
	loop->pending_off += bytes;
	if (loop->pending_off > 65536) {
		loop->pending.erase(loop->pending.begin(),
			loop->pending.begin() + loop->pending_off);
		loop->pending_off = 0;
	}
	memset(header, 0, sizeof(*header));
	header->type = B_MEDIA_RAW_AUDIO;
	header->size_used = bytes;
	header->start_time = loop->samples_out * 1000000LL / loop->out_rate;
	header->u.raw_audio.frame_rate = loop->out_rate;
	header->u.raw_audio.channel_count = loop->out_channels;
	loop->samples_out += give;
	*frame_count = give;
	return B_OK;
}
