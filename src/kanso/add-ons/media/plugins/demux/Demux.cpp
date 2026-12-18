#include "../common/ChunkFlag.h"
#include "../common/CodecMap.h"

extern "C" {
#include <libavformat/avformat.h>
}

#include <ReaderPlugin.h>
#include <WriterPlugin.h>

#include <new>
#include <stdio.h>
#include <string.h>

#include <deque>
#include <mutex>
#include <vector>

namespace {

int64_t to_us(int64_t ts, AVRational tb)
{
	if (ts == AV_NOPTS_VALUE || tb.num == 0 || tb.den == 0)
		return 0;
	return static_cast<int64_t>((static_cast<__int128>(ts) * tb.num * 1000000)
		/ tb.den);
}

int64_t us_to_ts(int64_t us, AVRational tb)
{
	if (tb.num == 0 || tb.den == 0)
		return 0;
	return static_cast<int64_t>((static_cast<__int128>(us) * tb.den)
		/ (static_cast<__int128>(tb.num) * 1000000));
}

int channel_count(const AVCodecParameters* par)
{
#if LIBAVCODEC_VERSION_MAJOR >= 59
	return par->ch_layout.nb_channels;
#else
	return par->channels;
#endif
}

void set_channels(AVCodecParameters* par, int channels)
{
#if LIBAVCODEC_VERSION_MAJOR >= 59
	av_channel_layout_default(&par->ch_layout, channels);
#else
	par->channels = channels;
	par->channel_layout = av_get_default_channel_layout(channels);
#endif
}

void log_av(const char* what, int err)
{
	char text[128];
	av_strerror(err, text, sizeof(text));
	fprintf(stderr, "kanso demux: %s: %s\n", what, text);
}

int read_packet(void* opaque, uint8_t* buf, int size)
{
	BPositionIO* io = static_cast<BPositionIO*>(opaque);
	ssize_t got = io->Read(buf, size);
	if (got < 0)
		return AVERROR(EIO);
	if (got == 0)
		return AVERROR_EOF;
	return static_cast<int>(got);
}

// FFmpeg 7 (libavformat 61) made the write callback's buffer const.
#if LIBAVFORMAT_VERSION_MAJOR >= 61
typedef const uint8_t KansoIoByte;
#else
typedef uint8_t KansoIoByte;
#endif

int write_packet(void* opaque, KansoIoByte* buf, int size)
{
	BPositionIO* io = static_cast<BPositionIO*>(opaque);
	int left = size;
	while (left > 0) {
		ssize_t wrote = io->Write(buf, left);
		if (wrote < 0)
			return AVERROR(EIO);
		if (wrote == 0)
			return AVERROR(EIO);
		buf += wrote;
		left -= static_cast<int>(wrote);
	}
	return size;
}

int64_t seek_packet(void* opaque, int64_t offset, int whence)
{
	BPositionIO* io = static_cast<BPositionIO*>(opaque);
	if ((whence & AVSEEK_SIZE) != 0) {
		off_t size = 0;
		if (io->GetSize(&size) != B_OK)
			return AVERROR(ENOSYS);
		return size;
	}
#ifdef AVSEEK_FORCE
	whence &= ~AVSEEK_FORCE;
#endif
	off_t pos = io->Seek(offset, static_cast<uint32>(whence));
	if (pos < 0)
		return AVERROR(EIO);
	return pos;
}

AVIOContext* make_io(BPositionIO* io, int write_flag)
{
	size_t alloc_size = 32 * 1024;
	uint8_t* buffer = static_cast<uint8_t*>(av_malloc(alloc_size));
	if (buffer == NULL)
		return NULL;
	AVIOContext* ctx = avio_alloc_context(buffer,
		static_cast<int>(alloc_size), write_flag, io,
		write_flag ? NULL : read_packet,
		write_flag ? write_packet : NULL,
		seek_packet);
	if (ctx == NULL)
		av_free(buffer);
	return ctx;
}

void free_io(AVIOContext* ctx)
{
	if (ctx == NULL)
		return;
	av_freep(&ctx->buffer);
	avio_context_free(&ctx);
}

struct Queued {
	std::vector<uint8_t> bytes;
	int64_t pts;
	bool key;
	int64_t pos;
};

struct Stream {
	int ffindex;
	bool video;
	int codec_id;
	int rate;
	int channels;
	int width;
	int height;
	int format;
	AVRational tb;
	int64_t duration;
	int64_t nb_frames;
	AVRational fps;
	std::vector<uint8_t> extra;
	std::deque<Queued> queue;
	Queued last;
};

class DemuxReader : public Reader {
public:
	DemuxReader()
		:
		fmt(NULL),
		avio(NULL),
		packet(NULL)
	{
		short_name[0] = '\0';
		pretty_name[0] = '\0';
		mime[0] = '\0';
		extension[0] = '\0';
	}

	virtual ~DemuxReader()
	{
		close_input();
	}

	virtual const char* Copyright()
	{
		return "Kanso demux (libavformat)";
	}

	virtual status_t Sniff(int32* streamCount)
	{
		std::lock_guard<std::mutex> guard(lock);
		status_t opened = open_input();
		if (opened != B_OK)
			return opened;
		*streamCount = static_cast<int32>(streams.size());
		return streams.empty() ? B_ERROR : B_OK;
	}

	virtual void GetFileFormatInfo(media_file_format* info)
	{
		std::lock_guard<std::mutex> guard(lock);
		memset(info, 0, sizeof(*info));
		info->capabilities = media_file_format::B_READABLE
			| media_file_format::B_IMPERFECTLY_SEEKABLE
			| media_file_format::B_KNOWS_ENCODED_AUDIO
			| media_file_format::B_KNOWS_ENCODED_VIDEO;
		info->family = B_MISC_FORMAT_FAMILY;
		info->version = 100;
		snprintf(info->short_name, sizeof(info->short_name), "%s", short_name);
		snprintf(info->pretty_name, sizeof(info->pretty_name), "%s", pretty_name);
		snprintf(info->mime_type, sizeof(info->mime_type), "%s", mime);
		snprintf(info->file_extension, sizeof(info->file_extension), "%s",
			extension);
	}

	virtual status_t AllocateCookie(int32 streamNumber, void** cookie)
	{
		std::lock_guard<std::mutex> guard(lock);
		if (streamNumber < 0 || streamNumber >= static_cast<int32>(streams.size()))
			return B_BAD_INDEX;
		int* index = new(std::nothrow) int(streamNumber);
		if (index == NULL)
			return B_NO_MEMORY;
		*cookie = index;
		return B_OK;
	}

	virtual status_t FreeCookie(void* cookie)
	{
		delete static_cast<int*>(cookie);
		return B_OK;
	}

	virtual status_t GetStreamInfo(void* cookie, int64* frameCount,
		bigtime_t* duration, media_format* format, const void** infoBuffer,
		size_t* infoSize)
	{
		std::lock_guard<std::mutex> guard(lock);
		Stream* stream = stream_at(cookie);
		if (stream == NULL)
			return B_BAD_INDEX;
		int64_t dur_us = stream->duration > 0
			? to_us(stream->duration, stream->tb) : 0;
		if (dur_us <= 0 && fmt != NULL && fmt->duration > 0)
			dur_us = fmt->duration;
		*duration = dur_us;
		// MP4 nb_frames counts codec packets. For AAC that is one packet
		// per 1024 samples, so using it as CountFrames() ends the track
		// after a fraction of a second and the rest is silence.
		if (stream->video) {
			if (stream->nb_frames > 0)
				*frameCount = stream->nb_frames;
			else if (stream->fps.den > 0 && dur_us > 0)
				*frameCount = dur_us * stream->fps.num
					/ (static_cast<int64_t>(stream->fps.den) * 1000000);
			else
				*frameCount = 0;
		} else if (stream->rate > 0 && dur_us > 0) {
			*frameCount = dur_us * stream->rate / 1000000;
		} else {
			*frameCount = 0;
		}

		format_set_codec(format, stream->codec_id);
		format_set_hint(format, stream->format);
		if (stream->video) {
			format->u.encoded_video.output.display.line_width = stream->width;
			format->u.encoded_video.output.display.line_count = stream->height;
			if (stream->fps.den > 0 && stream->fps.num > 0) {
				format->u.encoded_video.output.field_rate
					= static_cast<float>(stream->fps.num)
						/ static_cast<float>(stream->fps.den);
			} else if (*frameCount > 1 && dur_us > 0) {
				format->u.encoded_video.output.field_rate
					= static_cast<float>(*frameCount) * 1000000.0f
						/ static_cast<float>(dur_us);
			}
		} else {
			format->u.encoded_audio.output.frame_rate = stream->rate;
			format->u.encoded_audio.output.channel_count = stream->channels;
		}
		*infoBuffer = stream->extra.empty() ? NULL : stream->extra.data();
		*infoSize = stream->extra.size();
		return B_OK;
	}

	virtual status_t Seek(void* cookie, uint32 flags, int64* frame,
		bigtime_t* time)
	{
		std::lock_guard<std::mutex> guard(lock);
		Stream* stream = stream_at(cookie);
		if (stream == NULL || fmt == NULL)
			return B_BAD_INDEX;
		int64_t ts = 0;
		if ((flags & B_MEDIA_SEEK_TO_FRAME) != 0 && frame != NULL) {
			if (!stream->video && stream->rate > 0)
				ts = us_to_ts(*frame * 1000000LL / stream->rate, stream->tb);
			else if (stream->fps.num > 0)
				ts = us_to_ts(*frame * 1000000LL * stream->fps.den / stream->fps.num,
					stream->tb);
		} else if ((flags & B_MEDIA_SEEK_TO_TIME) != 0 && time != NULL) {
			ts = us_to_ts(*time, stream->tb);
		} else {
			return B_BAD_VALUE;
		}
		int err = av_seek_frame(fmt, stream->ffindex, ts, AVSEEK_FLAG_BACKWARD);
		for (size_t i = 0; i < streams.size(); i++)
			streams[i].queue.clear();
		if (err < 0) {
			log_av("seek", err);
			return B_ERROR;
		}
		return B_OK;
	}

	virtual status_t FindKeyFrame(void* cookie, uint32 flags, int64* frame,
		bigtime_t* time)
	{
		// libavformat seeks by time. There is no separate keyframe index,
		// so the requested position is the one Seek() will use.
		(void)cookie;
		if ((flags & B_MEDIA_SEEK_TO_FRAME) != 0)
			return frame != NULL ? B_OK : B_BAD_VALUE;
		if ((flags & B_MEDIA_SEEK_TO_TIME) != 0)
			return time != NULL ? B_OK : B_BAD_VALUE;
		return B_BAD_VALUE;
	}

	virtual status_t GetNextChunk(void* cookie, const void** chunkBuffer,
		size_t* chunkSize, media_header* header)
	{
		std::lock_guard<std::mutex> guard(lock);
		Stream* stream = stream_at(cookie);
		if (stream == NULL || fmt == NULL || packet == NULL)
			return B_BAD_INDEX;
		while (stream->queue.empty()) {
			int err = av_read_frame(fmt, packet);
			if (err == AVERROR_EOF)
				return B_LAST_BUFFER_ERROR;
			if (err < 0) {
				log_av("read", err);
				return B_ERROR;
			}
			int which = -1;
			for (size_t i = 0; i < streams.size(); i++) {
				if (streams[i].ffindex == packet->stream_index) {
					which = static_cast<int>(i);
					break;
				}
			}
			if (which >= 0) {
				if (streams[which].queue.size() > 4096) {
					av_packet_unref(packet);
					return B_ERROR;
				}
				Queued item;
				if (packet->size > 0 && packet->data != NULL) {
					item.bytes.assign(packet->data, packet->data + packet->size);
				}
				item.pts = packet->pts;
				item.key = (packet->flags & AV_PKT_FLAG_KEY) != 0;
				item.pos = packet->pos;
				streams[which].queue.push_back(std::move(item));
			}
			av_packet_unref(packet);
		}
		stream->last = std::move(stream->queue.front());
		stream->queue.pop_front();
		static const uint8_t empty = 0;
		if (stream->last.bytes.empty()) {
			*chunkBuffer = &empty;
			*chunkSize = 0;
		} else {
			*chunkBuffer = stream->last.bytes.data();
			*chunkSize = stream->last.bytes.size();
		}
		memset(header, 0, sizeof(*header));
		header->type = stream->video ? B_MEDIA_ENCODED_VIDEO : B_MEDIA_ENCODED_AUDIO;
		header->size_used = *chunkSize;
		header->start_time = to_us(stream->last.pts, stream->tb);
		header->file_pos = stream->last.pos > 0 ? stream->last.pos : 0;
		uint32 key = stream->last.key ? B_MEDIA_KEY_FRAME : 0;
		if (stream->video)
			header->u.encoded_video.field_flags = key;
		else
			header->u.encoded_audio.buffer_flags = key;
		return B_OK;
	}

private:
	Stream* stream_at(void* cookie)
	{
		if (cookie == NULL)
			return NULL;
		int index = *static_cast<int*>(cookie);
		if (index < 0 || index >= static_cast<int>(streams.size()))
			return NULL;
		return &streams[index];
	}

	status_t open_input()
	{
		close_input();
		BPositionIO* io = dynamic_cast<BPositionIO*>(Source());
		if (io == NULL)
			return B_BAD_VALUE;
		/* Sun .au belongs to au_reader. libavformat on the host would
		 * claim it first and the image build does not enable that demuxer.
		 */
		uint8_t magic[4] = {};
		ssize_t magic_n = io->Read(magic, 4);
		io->Seek(0, SEEK_SET);
		if (magic_n == 4 && memcmp(magic, ".snd", 4) == 0)
			return B_ERROR;
		avio = make_io(io, 0);
		if (avio == NULL)
			return B_NO_MEMORY;
		fmt = avformat_alloc_context();
		if (fmt == NULL)
			return B_NO_MEMORY;
		fmt->pb = avio;
		fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
		int err = avformat_open_input(&fmt, NULL, NULL, NULL);
		if (err < 0) {
			fmt = NULL;
			log_av("open", err);
			return B_ERROR;
		}
		err = avformat_find_stream_info(fmt, NULL);
		if (err < 0) {
			log_av("stream info", err);
			return B_ERROR;
		}
		avformat_seek_file(fmt, -1, INT64_MIN, 0, INT64_MAX, 0);
		packet = av_packet_alloc();
		if (packet == NULL)
			return B_NO_MEMORY;
		collect_streams();
		name_container();
		return B_OK;
	}

	void collect_streams()
	{
		streams.clear();
		for (unsigned i = 0; i < fmt->nb_streams; i++) {
			AVStream* st = fmt->streams[i];
			AVCodecParameters* par = st->codecpar;
			if (par->codec_type != AVMEDIA_TYPE_AUDIO
				&& par->codec_type != AVMEDIA_TYPE_VIDEO) {
				continue;
			}
			if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
				continue;
			Stream stream;
			stream.ffindex = static_cast<int>(i);
			stream.video = par->codec_type == AVMEDIA_TYPE_VIDEO;
			stream.codec_id = par->codec_id;
			stream.rate = par->sample_rate;
			stream.channels = channel_count(par);
			stream.width = par->width;
			stream.height = par->height;
			stream.format = par->format;
			stream.tb = st->time_base;
			stream.duration = st->duration;
			stream.nb_frames = st->nb_frames;
			stream.fps = st->avg_frame_rate;
			if (stream.fps.num <= 0 || stream.fps.den <= 0)
				stream.fps = st->r_frame_rate;
			if (par->extradata_size > 0 && par->extradata != NULL) {
				stream.extra.assign(par->extradata,
					par->extradata + par->extradata_size);
			}
			streams.push_back(std::move(stream));
		}
	}

	void name_container()
	{
		const char* name = fmt->iformat != NULL ? fmt->iformat->name : "";
		snprintf(short_name, sizeof(short_name), "media");
		snprintf(pretty_name, sizeof(pretty_name), "Media");
		snprintf(mime, sizeof(mime), "application/octet-stream");
		snprintf(extension, sizeof(extension), "dat");
		if (strstr(name, "ogg") != NULL) {
			snprintf(short_name, sizeof(short_name), "ogg");
			snprintf(pretty_name, sizeof(pretty_name), "Ogg");
			snprintf(mime, sizeof(mime), "audio/ogg");
			snprintf(extension, sizeof(extension), "ogg");
		} else if (strstr(name, "wav") != NULL) {
			snprintf(short_name, sizeof(short_name), "wav");
			snprintf(pretty_name, sizeof(pretty_name), "WAV");
			snprintf(mime, sizeof(mime), "audio/wav");
			snprintf(extension, sizeof(extension), "wav");
		} else if (strstr(name, "matroska") != NULL || strstr(name, "webm") != NULL) {
			snprintf(short_name, sizeof(short_name), "webm");
			snprintf(pretty_name, sizeof(pretty_name), "WebM");
			snprintf(mime, sizeof(mime), "video/webm");
			snprintf(extension, sizeof(extension), "webm");
		} else if (strstr(name, "mov") != NULL || strstr(name, "mp4") != NULL) {
			snprintf(short_name, sizeof(short_name), "mp4");
			snprintf(pretty_name, sizeof(pretty_name), "MPEG-4");
			snprintf(mime, sizeof(mime), "video/mp4");
			snprintf(extension, sizeof(extension), "mp4");
		}
	}

	void close_input()
	{
		if (packet != NULL)
			av_packet_free(&packet);
		if (fmt != NULL) {
			AVIOContext* pb = fmt->pb;
			fmt->pb = NULL;
			avformat_free_context(fmt);
			fmt = NULL;
			if (pb == avio)
				avio = NULL;
			free_io(pb);
		}
		free_io(avio);
		avio = NULL;
		streams.clear();
	}

	std::mutex lock;
	AVFormatContext* fmt;
	AVIOContext* avio;
	AVPacket* packet;
	std::vector<Stream> streams;
	char short_name[32];
	char pretty_name[64];
	char mime[64];
	char extension[8];
};

class DemuxWriter : public Writer {
public:
	DemuxWriter()
		:
		fmt(NULL),
		avio(NULL),
		header_written(false)
	{
		mux[0] = '\0';
	}

	virtual ~DemuxWriter()
	{
		Close();
	}

	virtual status_t Init(const media_file_format* fileFormat)
	{
		if (fileFormat == NULL)
			return B_BAD_VALUE;
		snprintf(mux, sizeof(mux), "%s", fileFormat->short_name);
		if (strcmp(mux, "ogg") != 0 && strcmp(mux, "wav") != 0)
			return B_ERROR;
		return B_OK;
	}

	virtual status_t SetCopyright(const char* copyright)
	{
		(void)copyright;
		return B_OK;
	}

	virtual status_t CommitHeader()
	{
		std::lock_guard<std::mutex> guard(lock);
		if (fmt == NULL)
			return B_NO_INIT;
		if (header_written)
			return B_OK;
		int err = avformat_write_header(fmt, NULL);
		if (err < 0) {
			log_av("write header", err);
			return B_ERROR;
		}
		header_written = true;
		return B_OK;
	}

	virtual status_t Flush()
	{
		std::lock_guard<std::mutex> guard(lock);
		if (fmt == NULL || !header_written)
			return B_OK;
		av_interleaved_write_frame(fmt, NULL);
		return B_OK;
	}

	virtual status_t Close()
	{
		std::lock_guard<std::mutex> guard(lock);
		if (fmt != NULL && header_written) {
			int err = av_write_trailer(fmt);
			if (err < 0)
				log_av("trailer", err);
		}
		header_written = false;
		if (fmt != NULL) {
			AVIOContext* pb = fmt->pb;
			fmt->pb = NULL;
			avformat_free_context(fmt);
			fmt = NULL;
			if (pb == avio)
				avio = NULL;
			free_io(pb);
		}
		free_io(avio);
		avio = NULL;
		return B_OK;
	}

	virtual status_t AllocateCookie(void** cookie, media_format* format,
		const media_codec_info* codecInfo)
	{
		std::lock_guard<std::mutex> guard(lock);
		if (format == NULL || codecInfo == NULL)
			return B_BAD_VALUE;
		if (header_written)
			return B_NOT_ALLOWED;
		if (fmt == NULL) {
			status_t opened = open_output();
			if (opened != B_OK)
				return opened;
		}
		int codec = codecInfo->sub_id;
		if (codec == 0)
			return B_BAD_VALUE;
		AVStream* st = avformat_new_stream(fmt, NULL);
		if (st == NULL)
			return B_NO_MEMORY;
		AVCodecParameters* par = st->codecpar;
		bool video = codec_is_video(codec);
		par->codec_type = video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO;
		par->codec_id = static_cast<AVCodecID>(codec);
		if (!video) {
			int rate = static_cast<int>(format->u.raw_audio.frame_rate + 0.5f);
			int channels = static_cast<int>(format->u.raw_audio.channel_count);
			if (rate < 1 || channels < 1)
				return B_BAD_VALUE;
			par->sample_rate = rate;
			set_channels(par, channels);
			par->format = codec == AV_CODEC_ID_VORBIS
				? AV_SAMPLE_FMT_FLTP : AV_SAMPLE_FMT_S16;
			st->time_base.num = 1;
			st->time_base.den = rate;
		} else {
			par->width = format->u.raw_video.display.line_width;
			par->height = format->u.raw_video.display.line_count;
			par->format = AV_PIX_FMT_YUV420P;
			st->time_base.num = 1;
			st->time_base.den = 25;
		}
		int* index = new(std::nothrow) int(st->index);
		if (index == NULL)
			return B_NO_MEMORY;
		*cookie = index;
		return B_OK;
	}

	virtual status_t FreeCookie(void* cookie)
	{
		delete static_cast<int*>(cookie);
		return B_OK;
	}

	virtual status_t SetCopyright(void* cookie, const char* copyright)
	{
		(void)cookie;
		(void)copyright;
		return B_OK;
	}

	virtual status_t AddTrackInfo(void* cookie, uint32 code, const void* data,
		size_t size, uint32 flags)
	{
		(void)cookie;
		(void)code;
		(void)data;
		(void)size;
		(void)flags;
		return B_OK;
	}

	virtual status_t WriteChunk(void* cookie, const void* chunk, size_t size,
		media_encode_info* info)
	{
		std::lock_guard<std::mutex> guard(lock);
		if (cookie == NULL || fmt == NULL)
			return B_NO_INIT;
		int index = *static_cast<int*>(cookie);
		if (index < 0 || index >= static_cast<int>(fmt->nb_streams))
			return B_BAD_INDEX;
		AVCodecParameters* par = fmt->streams[index]->codecpar;
		if (info != NULL && (info->flags & kKansoExtradataChunk) != 0) {
			av_freep(&par->extradata);
			par->extradata = static_cast<uint8_t*>(
				av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE));
			if (par->extradata == NULL)
				return B_NO_MEMORY;
			if (size > 0 && chunk != NULL)
				memcpy(par->extradata, chunk, size);
			par->extradata_size = static_cast<int>(size);
			par->initial_padding = info->used_data_size;
			return B_OK;
		}
		if (!header_written)
			return B_NO_INIT;
		AVPacket* pkt = av_packet_alloc();
		if (pkt == NULL)
			return B_NO_MEMORY;
		if (size > 0) {
			if (av_new_packet(pkt, static_cast<int>(size)) < 0) {
				av_packet_free(&pkt);
				return B_NO_MEMORY;
			}
			memcpy(pkt->data, chunk, size);
		}
		pkt->stream_index = index;
		int64_t pts = info != NULL
			? us_to_ts(info->start_time, fmt->streams[index]->time_base) : 0;
		pkt->pts = pts;
		pkt->dts = pts;
		if (info != NULL && (info->flags & B_MEDIA_KEY_FRAME) != 0)
			pkt->flags |= AV_PKT_FLAG_KEY;
		int err = av_interleaved_write_frame(fmt, pkt);
		av_packet_free(&pkt);
		if (err < 0) {
			log_av("write", err);
			return B_ERROR;
		}
		return B_OK;
	}

private:
	status_t open_output()
	{
		BPositionIO* io = dynamic_cast<BPositionIO*>(Target());
		if (io == NULL)
			return B_BAD_VALUE;
		int err = avformat_alloc_output_context2(&fmt, NULL, mux, NULL);
		if (err < 0 || fmt == NULL) {
			log_av("muxer", err);
			return B_ERROR;
		}
		avio = make_io(io, 1);
		if (avio == NULL)
			return B_NO_MEMORY;
		fmt->pb = avio;
		fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
		return B_OK;
	}

	std::mutex lock;
	AVFormatContext* fmt;
	AVIOContext* avio;
	bool header_written;
	char mux[32];
};

void fill_format(media_file_format* format, const char* short_name,
	const char* pretty, const char* mime, const char* extension,
	media_format_family family, uint32 seek)
{
	memset(format, 0, sizeof(*format));
	format->capabilities = media_file_format::B_READABLE
		| media_file_format::B_WRITABLE
		| media_file_format::B_KNOWS_ENCODED_AUDIO | seek;
	format->family = family;
	format->version = 100;
	snprintf(format->short_name, sizeof(format->short_name), "%s", short_name);
	snprintf(format->pretty_name, sizeof(format->pretty_name), "%s", pretty);
	snprintf(format->mime_type, sizeof(format->mime_type), "%s", mime);
	snprintf(format->file_extension, sizeof(format->file_extension), "%s",
		extension);
}

const media_file_format* file_formats(size_t* count)
{
	static media_file_format table[2];
	static bool ready = false;
	if (!ready) {
		fill_format(&table[0], "ogg", "Ogg", "audio/ogg", "ogg",
			B_MISC_FORMAT_FAMILY, media_file_format::B_IMPERFECTLY_SEEKABLE);
		fill_format(&table[1], "wav", "WAV", "audio/wav", "wav",
			B_WAV_FORMAT_FAMILY, media_file_format::B_PERFECTLY_SEEKABLE);
		ready = true;
	}
	*count = 2;
	return table;
}

class DemuxPlugin : public ReaderPlugin, public WriterPlugin {
public:
	virtual Reader* NewReader()
	{
		return new(std::nothrow) DemuxReader();
	}

	virtual Writer* NewWriter()
	{
		return new(std::nothrow) DemuxWriter();
	}

	virtual status_t GetSupportedFileFormats(const media_file_format** formats,
		size_t* count)
	{
		*formats = file_formats(count);
		return B_OK;
	}
};

}

extern "C" __attribute__((visibility("default")))
MediaPlugin* instantiate_plugin()
{
	return new(std::nothrow) DemuxPlugin();
}
