/*
 * Kanso BSimpleGameSound — plays a sound from raw in-memory data,
 * a file path, or an entry_ref. File loading decodes WAV headers
 * directly (no BMediaFile dependency).
 */

#include <SimpleGameSound.h>

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>

#include <Entry.h>
#include <MediaDefs.h>
#include <Path.h>

#include "GameSoundBuffer.h"
#include "GameSoundDevice.h"
#include "GSUtility.h"


// WAV header structures for direct file loading
struct wav_riff_header {
	char		id[4];
	uint32_t	size;
	char		format[4];
};


struct wav_chunk_header {
	char		id[4];
	uint32_t	size;
};


struct wav_fmt_chunk {
	uint16_t	audioFormat;
	uint16_t	numChannels;
	uint32_t	sampleRate;
	uint32_t	byteRate;
	uint16_t	blockAlign;
	uint16_t	bitsPerSample;
};


static status_t
LoadWAV(const char* path, void** outData, int64* outFrames,
	gs_audio_format* outFormat)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return B_ENTRY_NOT_FOUND;

	wav_riff_header riff;
	if (read(fd, &riff, sizeof(riff)) != sizeof(riff)
		|| memcmp(riff.id, "RIFF", 4) != 0
		|| memcmp(riff.format, "WAVE", 4) != 0) {
		close(fd);
		return B_BAD_DATA;
	}

	wav_fmt_chunk fmt;
	memset(&fmt, 0, sizeof(fmt));
	bool foundFmt = false;
	bool foundData = false;
	void* data = NULL;
	int64 frames = 0;

	while (!foundData) {
		wav_chunk_header chunk;
		if (read(fd, &chunk, sizeof(chunk)) != sizeof(chunk))
			break;

		if (memcmp(chunk.id, "fmt ", 4) == 0) {
			size_t toRead = chunk.size < sizeof(fmt) ? chunk.size : sizeof(fmt);
			if (read(fd, &fmt, toRead) != (ssize_t)toRead) {
				close(fd);
				return B_BAD_DATA;
			}
			if (chunk.size > toRead)
				lseek(fd, chunk.size - toRead, SEEK_CUR);
			foundFmt = true;
		} else if (memcmp(chunk.id, "data", 4) == 0 && foundFmt) {
			if (fmt.audioFormat != 1 && fmt.audioFormat != 3) {
				close(fd);
				return B_BAD_DATA;
			}

			data = malloc(chunk.size);
			if (data == NULL) {
				close(fd);
				return B_NO_MEMORY;
			}

			ssize_t bytesRead = read(fd, data, chunk.size);
			if (bytesRead <= 0) {
				free(data);
				close(fd);
				return B_BAD_DATA;
			}

			size_t frameSize = fmt.numChannels * (fmt.bitsPerSample / 8);
			frames = bytesRead / frameSize;
			foundData = true;
		} else {
			lseek(fd, chunk.size, SEEK_CUR);
		}
	}

	close(fd);

	if (!foundFmt || !foundData || data == NULL) {
		free(data);
		return B_BAD_DATA;
	}

	memset(outFormat, 0, sizeof(gs_audio_format));
	outFormat->frame_rate = (float)fmt.sampleRate;
	outFormat->channel_count = fmt.numChannels;
	outFormat->byte_order = B_MEDIA_HOST_ENDIAN;
	outFormat->buffer_size = frames * fmt.numChannels * (fmt.bitsPerSample / 8);

	switch (fmt.bitsPerSample) {
		case 8:
			outFormat->format = gs_audio_format::B_GS_U8;
			break;
		case 16:
			outFormat->format = gs_audio_format::B_GS_S16;
			break;
		case 32:
			if (fmt.audioFormat == 3)
				outFormat->format = gs_audio_format::B_GS_F;
			else
				outFormat->format = gs_audio_format::B_GS_S32;
			break;
		default:
			free(data);
			return B_BAD_DATA;
	}

	*outData = data;
	*outFrames = frames;
	return B_OK;
}


BSimpleGameSound::BSimpleGameSound(const entry_ref* inFile,
	BGameSoundDevice* device)
	:
	BGameSound(device)
{
	if (InitCheck() == B_OK)
		SetInitError(Init(inFile));
}


BSimpleGameSound::BSimpleGameSound(const char* inFile,
	BGameSoundDevice* device)
	:
	BGameSound(device)
{
	if (InitCheck() == B_OK) {
		entry_ref file;
		if (get_ref_for_path(inFile, &file) != B_OK)
			SetInitError(B_ENTRY_NOT_FOUND);
		else
			SetInitError(Init(&file));
	}
}


BSimpleGameSound::BSimpleGameSound(const void* inData, size_t inFrameCount,
	const gs_audio_format* format, BGameSoundDevice* device)
	:
	BGameSound(device)
{
	if (InitCheck() != B_OK)
		return;

	gs_audio_format actual = *format;
	if (actual.byte_order == 0)
		actual.byte_order = B_MEDIA_HOST_ENDIAN;

	size_t frameSize = get_sample_size(format->format) * format->channel_count;
	void* data = new(std::nothrow) char[inFrameCount * frameSize];
	if (data == NULL) {
		SetInitError(B_NO_MEMORY);
		return;
	}
	memcpy(data, inData, inFrameCount * frameSize);

	SetInitError(Init(data, inFrameCount, &actual));
}


BSimpleGameSound::BSimpleGameSound(const BSimpleGameSound& other)
	:
	BGameSound(other)
{
	gs_audio_format format;
	void* data = NULL;

	status_t error = other.Device()->Buffer(other.ID(), &format, data);
	if (error != B_OK) {
		SetInitError(error);
		return;
	}

	Init(data, 0, &format);
}


BSimpleGameSound::~BSimpleGameSound()
{
}


BGameSound*
BSimpleGameSound::Clone() const
{
	gs_audio_format format;
	void* data = NULL;

	status_t error = Device()->Buffer(ID(), &format, data);
	if (error != B_OK)
		return NULL;

	BSimpleGameSound* clone = new(std::nothrow) BSimpleGameSound(data, 0,
		&format, Device());
	return clone;
}


status_t
BSimpleGameSound::Perform(int32 selector, void* data)
{
	return B_ERROR;
}


status_t
BSimpleGameSound::SetIsLooping(bool looping)
{
	gs_attribute attribute;
	attribute.attribute = B_GS_LOOPING;
	attribute.value = (looping) ? -1.0 : 0.0;
	attribute.duration = bigtime_t(0);
	attribute.flags = 0;
	return Device()->SetAttributes(ID(), &attribute, 1);
}


bool
BSimpleGameSound::IsLooping() const
{
	gs_attribute attribute;
	attribute.attribute = B_GS_LOOPING;
	attribute.flags = 0;
	if (Device()->GetAttributes(ID(), &attribute, 1) != B_OK)
		return false;
	return bool(attribute.value);
}


status_t
BSimpleGameSound::Init(const entry_ref* inFile)
{
	BPath path(inFile);
	if (path.InitCheck() != B_OK)
		return path.InitCheck();

	void* data = NULL;
	int64 frames = 0;
	gs_audio_format format;

	status_t error = LoadWAV(path.Path(), &data, &frames, &format);
	if (error != B_OK)
		return error;

	error = Init(data, frames, &format);
	free(data);
	return error;
}


status_t
BSimpleGameSound::Init(const void* inData, int64 inFrameCount,
	const gs_audio_format* format)
{
	gs_id sound;

	status_t error = Device()->CreateBuffer(&sound, format, inData,
		inFrameCount);
	if (error != B_OK)
		return error;

	return BGameSound::Init(sound);
}


status_t BSimpleGameSound::_Reserved_BSimpleGameSound_0(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_1(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_2(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_3(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_4(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_5(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_6(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_7(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_8(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_9(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_10(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_11(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_12(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_13(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_14(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_15(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_16(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_17(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_18(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_19(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_20(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_21(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_22(int32, ...) { return B_ERROR; }
status_t BSimpleGameSound::_Reserved_BSimpleGameSound_23(int32, ...) { return B_ERROR; }
