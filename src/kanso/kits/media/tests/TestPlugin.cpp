// A media plug-in for MediaPluginTest.cpp: a streamer for test: URLs, a reader
// for what that returns, a decoder and an encoder.
#include <string.h>

#include <DataIO.h>
#include <String.h>
#include <Url.h>

#include <DecoderPlugin.h>
#include <EncoderPlugin.h>
#include <ReaderPlugin.h>
#include <StreamerPlugin.h>

#include "TestPlugin.h"


static const char kMagic[] = "kanso test media";


static media_format
RawFormat()
{
	media_format format;
	format.type = B_MEDIA_RAW_AUDIO;
	format.u.raw_audio = media_raw_audio_format::wildcard;
	format.u.raw_audio.format = media_raw_audio_format::B_AUDIO_SHORT;
	format.u.raw_audio.channel_count = 2;
	format.u.raw_audio.byte_order = B_MEDIA_HOST_ENDIAN;
	format.u.raw_audio.buffer_size = 4096;
	format.u.raw_audio.frame_rate = gTestPluginState.frameRate;
	return format;
}


class TestSource : public BMallocIO {
public:
	TestSource()
	{
		Write(kMagic, sizeof(kMagic));
		gTestPluginState.liveSources++;
	}

	virtual ~TestSource()
	{
		gTestPluginState.liveSources--;
	}
};


class TestStreamer : public Streamer {
public:
	virtual status_t Sniff(const BUrl& url, BDataIO** source)
	{
		if (!url.UrlString().StartsWith("test:"))
			return B_ERROR;
		*source = new TestSource;
		return B_OK;
	}
};


class TestReader : public Reader {
public:
	virtual const char* Copyright()
	{
		return "";
	}

	virtual status_t Sniff(int32* streamCount)
	{
		BPositionIO* source = dynamic_cast<BPositionIO*>(Source());
		char magic[sizeof(kMagic)] = {};
		if (source == NULL
			|| source->ReadAt(0, magic, sizeof(magic)) != sizeof(magic)
			|| memcmp(magic, kMagic, sizeof(magic)) != 0) {
			return B_ERROR;
		}
		*streamCount = 1;
		return B_OK;
	}

	virtual void GetFileFormatInfo(media_file_format* format)
	{
		memset((void*)format, 0, sizeof(*format));
	}

	virtual status_t AllocateCookie(int32, void** cookie)
	{
		*cookie = this;
		return B_OK;
	}

	virtual status_t FreeCookie(void*)
	{
		return B_OK;
	}

	virtual status_t GetStreamInfo(void*, int64* frameCount,
		bigtime_t* duration, media_format* format, const void** infoBuffer,
		size_t* infoSize)
	{
		*frameCount = 441000;
		*duration = 10000000;
		*format = RawFormat();
		*infoBuffer = NULL;
		*infoSize = 0;
		return B_OK;
	}

	virtual status_t Seek(void*, uint32 flags, int64* frame, bigtime_t* time)
	{
		if ((flags & B_MEDIA_SEEK_TO_TIME) != 0)
			*frame = *time * 441 / 10000;
		else
			*time = *frame * 10000 / 441;
		return B_OK;
	}

	virtual status_t GetNextChunk(void*, const void**, size_t*, media_header*)
	{
		return B_LAST_BUFFER_ERROR;
	}
};


class TestDecoder : public Decoder {
public:
	virtual void GetCodecInfo(media_codec_info* info)
	{
		strlcpy(info->pretty_name, "Kanso test", sizeof(info->pretty_name));
		strlcpy(info->short_name, "test", sizeof(info->short_name));
	}

	virtual status_t Setup(media_format*, const void*, size_t)
	{
		return B_OK;
	}

	virtual status_t NegotiateOutputFormat(media_format* format)
	{
		*format = RawFormat();
		return B_OK;
	}

	virtual status_t SeekedTo(int64, bigtime_t)
	{
		return gTestPluginState.refuseSeek ? B_ERROR : B_OK;
	}

	virtual status_t Decode(void*, int64* frameCount, media_header* header,
		media_decode_info*)
	{
		*frameCount = 441;
		header->start_time = 1000000;
		return B_OK;
	}
};


class TestEncoder : public Encoder {
public:
	virtual status_t AcceptedFormat(const media_format*, media_format*)
	{
		return B_OK;
	}

	virtual status_t SetUp(const media_format*)
	{
		return B_OK;
	}

	virtual status_t Encode(const void*, int64, media_encode_info*)
	{
		return B_OK;
	}
};


class TestPlugin : public ReaderPlugin, public DecoderPlugin,
	public EncoderPlugin, public StreamerPlugin {
public:
	virtual Reader* NewReader()
	{
		return new TestReader;
	}

	virtual Decoder* NewDecoder(uint)
	{
		return new TestDecoder;
	}

	virtual status_t GetSupportedFormats(media_format** formats, size_t* count)
	{
		static media_format sFormat;
		sFormat.type = B_MEDIA_RAW_AUDIO;
		sFormat.u.raw_audio = media_raw_audio_format::wildcard;
		*formats = &sFormat;
		*count = 1;
		return B_OK;
	}

	virtual Encoder* NewEncoder(const media_codec_info&)
	{
		return new TestEncoder;
	}

	virtual Encoder* NewEncoder(const media_format&)
	{
		return new TestEncoder;
	}

	virtual status_t RegisterNextEncoder(int32* cookie, media_codec_info* info,
		media_format_family* family, media_format* input, media_format* output)
	{
		if ((*cookie)++ != 0)
			return B_ERROR;
		strlcpy(info->pretty_name, "Kanso test", sizeof(info->pretty_name));
		strlcpy(info->short_name, "test", sizeof(info->short_name));
		*family = B_ANY_FORMAT_FAMILY;
		*input = RawFormat();
		output->Clear();
		output->type = B_MEDIA_ENCODED_AUDIO;
		output->u.encoded_audio = media_encoded_audio_format::wildcard;
		output->u.encoded_audio.encoding
			= (media_encoded_audio_format::audio_encoding)7;
		return B_OK;
	}

	virtual Streamer* NewStreamer()
	{
		return new TestStreamer;
	}
};


MediaPlugin*
instantiate_plugin()
{
	return new TestPlugin;
}
