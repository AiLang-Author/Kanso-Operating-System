/*
 * Kanso BFileGameSound — streams audio from a file.
 * Reads WAV directly (no BMediaFile). Supports looping and pause
 * with gain ramp.
 */

#include <FileGameSound.h>

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>

#include <Entry.h>
#include <File.h>
#include <MediaDefs.h>
#include <Path.h>

#include "GameSoundDevice.h"
#include "GSUtility.h"


struct _gs_media_tracker {
	int			fd;
	off_t		dataOffset;
	off_t		dataSize;
	int64		frames;
	size_t		position;
};


template<typename T, int32 min, int32 middle, int32 max>
static bool
ApplyPauseRamp(_gs_ramp* ramp, T* dest, const T* src, size_t* bytes)
{
	size_t samples = *bytes / sizeof(T);

	for (size_t sample = 0; sample < samples; sample++) {
		float gain = *ramp->value;
		dest[sample] = clamp<T, min, max>(float(src[sample] - middle) * gain
			+ middle);

		if (ChangeRamp(ramp)) {
			*bytes = sample * sizeof(T);
			return true;
		}
	}
	return false;
}


BFileGameSound::BFileGameSound(const entry_ref* file, bool looping,
	BGameSoundDevice* device)
	:
	BStreamingGameSound(device),
	fAudioStream(NULL),
	fStopping(false),
	fLooping(looping),
	fBuffer(NULL),
	fFrameSize(0),
	fBufferSize(0),
	fPlayPosition(0),
	fPausing(NULL),
	fPaused(false),
	fPauseGain(1.0),
	fDataSource(NULL)
{
	if (InitCheck() == B_OK) {
		BPath path(file);
		if (path.InitCheck() == B_OK) {
			BFile* bfile = new(std::nothrow) BFile(file, B_READ_ONLY);
			SetInitError(Init(bfile));
		} else {
			SetInitError(path.InitCheck());
		}
	}
}


BFileGameSound::BFileGameSound(const char* file, bool looping,
	BGameSoundDevice* device)
	:
	BStreamingGameSound(device),
	fAudioStream(NULL),
	fStopping(false),
	fLooping(looping),
	fBuffer(NULL),
	fFrameSize(0),
	fBufferSize(0),
	fPlayPosition(0),
	fPausing(NULL),
	fPaused(false),
	fPauseGain(1.0),
	fDataSource(NULL)
{
	if (InitCheck() == B_OK) {
		entry_ref ref;
		if (get_ref_for_path(file, &ref) != B_OK)
			SetInitError(B_ENTRY_NOT_FOUND);
		else {
			BFile* bfile = new(std::nothrow) BFile(&ref, B_READ_ONLY);
			SetInitError(Init(bfile));
		}
	}
}


BFileGameSound::BFileGameSound(BDataIO* data, bool looping,
	BGameSoundDevice* device)
	:
	BStreamingGameSound(device),
	fAudioStream(NULL),
	fStopping(false),
	fLooping(looping),
	fBuffer(NULL),
	fFrameSize(0),
	fBufferSize(0),
	fPlayPosition(0),
	fPausing(NULL),
	fPaused(false),
	fPauseGain(1.0),
	fDataSource(NULL)
{
	if (InitCheck() == B_OK)
		SetInitError(Init(data));
}


BFileGameSound::~BFileGameSound()
{
	if (fAudioStream != NULL) {
		if (fAudioStream->fd >= 0)
			close(fAudioStream->fd);
		delete fAudioStream;
	}

	delete[] fBuffer;
	delete fPausing;
	delete fDataSource;
}


BGameSound*
BFileGameSound::Clone() const
{
	return NULL;
}


status_t
BFileGameSound::StartPlaying()
{
	if (IsPlaying())
		StopPlaying();

	return BStreamingGameSound::StartPlaying();
}


status_t
BFileGameSound::StopPlaying()
{
	status_t error = BStreamingGameSound::StopPlaying();

	if (fAudioStream != NULL && fAudioStream->fd >= 0) {
		lseek(fAudioStream->fd, fAudioStream->dataOffset, SEEK_SET);
		fAudioStream->position = 0;
	}

	fStopping = false;
	fPlayPosition = 0;

	return error;
}


status_t
BFileGameSound::Preload()
{
	if (!IsPlaying())
		Load();
	return B_OK;
}


void
BFileGameSound::FillBuffer(void* inBuffer, size_t inByteCount)
{
	char* buffer = (char*)inBuffer;
	size_t out_offset = 0;

	while (inByteCount > 0 && (!fPaused || fPausing != NULL)) {
		if (fPlayPosition == 0 || fPlayPosition >= fBufferSize) {
			if (!Load())
				break;
		}

		size_t bytes = fBufferSize - fPlayPosition;
		if (bytes > inByteCount)
			bytes = inByteCount;

		if (fPausing != NULL) {
			Lock();

			bool rampDone = false;

			switch (Format().format) {
				case gs_audio_format::B_GS_U8:
					rampDone = ApplyPauseRamp<uint8, 0, 128, UINT8_MAX>(
						fPausing, (uint8*)&buffer[out_offset],
						(uint8*)&fBuffer[fPlayPosition], &bytes);
					break;

				case gs_audio_format::B_GS_S16:
					rampDone = ApplyPauseRamp<int16, INT16_MIN, 0, INT16_MAX>(
						fPausing, (int16*)&buffer[out_offset],
						(int16*)&fBuffer[fPlayPosition], &bytes);
					break;

				case gs_audio_format::B_GS_S32:
					rampDone = ApplyPauseRamp<int32, INT32_MIN, 0, INT32_MAX>(
						fPausing, (int32*)&buffer[out_offset],
						(int32*)&fBuffer[fPlayPosition], &bytes);
					break;

				case gs_audio_format::B_GS_F:
					rampDone = ApplyPauseRamp<float, -1, 0, 1>(
						fPausing, (float*)&buffer[out_offset],
						(float*)&fBuffer[fPlayPosition], &bytes);
					break;
			}

			if (rampDone) {
				delete fPausing;
				fPausing = NULL;
			}

			Unlock();
		} else {
			memcpy(&buffer[out_offset], &fBuffer[fPlayPosition], bytes);
		}

		inByteCount -= bytes;
		out_offset += bytes;
		fPlayPosition += bytes;
	}

	if (inByteCount > 0) {
		int middle = 0;
		if (Format().format == gs_audio_format::B_GS_U8)
			middle = 128;
		memset(&buffer[out_offset], middle, inByteCount);
	}
}


status_t
BFileGameSound::Perform(int32 selector, void* data)
{
	return B_ERROR;
}


status_t
BFileGameSound::SetPaused(bool isPaused, bigtime_t rampTime)
{
	if (fPaused == isPaused)
		return EALREADY;

	Lock();

	delete fPausing;
	fPausing = NULL;

	if (rampTime > 100000) {
		if (isPaused)
			fPausing = InitRamp(&fPauseGain, 0.0, Format().frame_rate, rampTime);
		else
			fPausing = InitRamp(&fPauseGain, 1.0, Format().frame_rate, rampTime);
	}

	fPaused = isPaused;
	Unlock();

	return B_OK;
}


int32
BFileGameSound::IsPaused()
{
	if (fPausing)
		return B_PAUSE_IN_PROGRESS;
	if (fPaused)
		return B_PAUSED;
	return B_NOT_PAUSED;
}


// WAV header structures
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


status_t
BFileGameSound::Init(BDataIO* data)
{
	fDataSource = data;
	if (fDataSource == NULL)
		return B_NO_MEMORY;

	// Try to get a file path from the BDataIO for direct fd access
	BFile* file = dynamic_cast<BFile*>(data);
	if (file == NULL || file->InitCheck() != B_OK)
		return B_BAD_VALUE;

	// Get the fd from the BFile
	int fd = file->Dup();
	if (fd < 0)
		return B_BAD_VALUE;

	// Parse the WAV header
	lseek(fd, 0, SEEK_SET);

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

	while (true) {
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

			fAudioStream = new(std::nothrow) _gs_media_tracker;
			if (fAudioStream == NULL) {
				close(fd);
				return B_NO_MEMORY;
			}

			fAudioStream->fd = fd;
			fAudioStream->dataOffset = lseek(fd, 0, SEEK_CUR);
			fAudioStream->dataSize = chunk.size;
			fAudioStream->position = 0;

			fFrameSize = fmt.numChannels * (fmt.bitsPerSample / 8);
			fAudioStream->frames = chunk.size / fFrameSize;

			gs_audio_format gsformat;
			memset(&gsformat, 0, sizeof(gs_audio_format));
			gsformat.frame_rate = (float)fmt.sampleRate;
			gsformat.channel_count = fmt.numChannels;
			gsformat.byte_order = B_MEDIA_HOST_ENDIAN;

			switch (fmt.bitsPerSample) {
				case 8:  gsformat.format = gs_audio_format::B_GS_U8;  break;
				case 16: gsformat.format = gs_audio_format::B_GS_S16; break;
				case 32:
					gsformat.format = (fmt.audioFormat == 3)
						? gs_audio_format::B_GS_F
						: gs_audio_format::B_GS_S32;
					break;
				default:
					close(fd);
					delete fAudioStream;
					fAudioStream = NULL;
					return B_BAD_DATA;
			}

			gs_audio_format dformat = Device()->Format();
			gsformat.buffer_size = 4096 * fFrameSize;

			fBufferSize = gsformat.buffer_size;
			if (fBufferSize < dformat.buffer_size)
				fBufferSize = dformat.buffer_size;

			int middle = 0;
			if (gsformat.format == gs_audio_format::B_GS_U8)
				middle = 128;
			fBuffer = new(std::nothrow) char[fBufferSize * 2];
			if (fBuffer == NULL) {
				close(fd);
				delete fAudioStream;
				fAudioStream = NULL;
				return B_NO_MEMORY;
			}
			memset(fBuffer, middle, fBufferSize * 2);

			gs_id sound;
			status_t error = Device()->CreateBuffer(&sound, this, &gsformat);
			if (error != B_OK)
				return error;

			return BGameSound::Init(sound);
		} else {
			lseek(fd, chunk.size, SEEK_CUR);
		}
	}

	close(fd);
	return B_BAD_DATA;
}


bool
BFileGameSound::Load()
{
	if (fAudioStream == NULL || fAudioStream->fd < 0)
		return false;

	ssize_t bytesRead = read(fAudioStream->fd, fBuffer, fBufferSize);
	if (bytesRead <= 0) {
		if (fLooping) {
			lseek(fAudioStream->fd, fAudioStream->dataOffset, SEEK_SET);
			fAudioStream->position = 0;
			bytesRead = read(fAudioStream->fd, fBuffer, fBufferSize);
			if (bytesRead <= 0)
				return false;
		} else {
			StopPlaying();
			return false;
		}
	}

	fBufferSize = bytesRead;
	fPlayPosition = 0;
	fAudioStream->position += bytesRead;
	return true;
}


bool
BFileGameSound::Read(void* buffer, size_t bytes)
{
	return false;
}


status_t BFileGameSound::_Reserved_BFileGameSound_0(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_1(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_2(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_3(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_4(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_5(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_6(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_7(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_8(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_9(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_10(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_11(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_12(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_13(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_14(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_15(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_16(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_17(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_18(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_19(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_20(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_21(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_22(int32, ...) { return B_ERROR; }
status_t BFileGameSound::_Reserved_BFileGameSound_23(int32, ...) { return B_ERROR; }
