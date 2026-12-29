/*
 * Kanso BGameSoundDevice — singleton sound device that manages
 * GameSoundBuffer instances. No BMediaRoster; buffers are mixed
 * in-process and played through BSoundPlayer (via libmedia.so).
 */

#include "GameSoundDevice.h"

#include <new>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <Errors.h>
#include <MediaDefs.h>
#include <pthread.h>

#include "GameSoundBuffer.h"


static const int32 kInitSoundCount = 32;
static const int32 kGrowth = 16;

static int32 sDeviceCount = 0;
static BGameSoundDevice* sDevice = NULL;
static pthread_mutex_t sDeviceRefCountLock = PTHREAD_MUTEX_INITIALIZER;


BGameSoundDevice*
BGameSoundDevice::GetDefaultDevice()
{
	pthread_mutex_lock(&sDeviceRefCountLock);

	if (!sDevice)
		sDevice = new BGameSoundDevice();

	sDeviceCount++;
	pthread_mutex_unlock(&sDeviceRefCountLock);
	return sDevice;
}


void
BGameSoundDevice::ReleaseDevice()
{
	pthread_mutex_lock(&sDeviceRefCountLock);

	sDeviceCount--;

	if (sDeviceCount <= 0) {
		delete sDevice;
		sDevice = NULL;
	}

	pthread_mutex_unlock(&sDeviceRefCountLock);
}


BGameSoundDevice::BGameSoundDevice()
	:
	fIsConnected(false),
	fSoundCount(kInitSoundCount)
{
	memset(&fFormat, 0, sizeof(gs_audio_format));

	fInitError = B_OK;

	fSounds = new GameSoundBuffer*[kInitSoundCount];
	for (int32 i = 0; i < kInitSoundCount; i++)
		fSounds[i] = NULL;

	fFormat.frame_rate = 44100.0f;
	fFormat.channel_count = 2;
	fFormat.format = gs_audio_format::B_GS_S16;
	fFormat.byte_order = B_MEDIA_HOST_ENDIAN;
	fFormat.buffer_size = 2048;
}


BGameSoundDevice::~BGameSoundDevice()
{
	for (int32 i = 0; i < fSoundCount; i++)
		delete fSounds[i];

	delete[] fSounds;
}


status_t
BGameSoundDevice::InitCheck() const
{
	return fInitError;
}


const gs_audio_format&
BGameSoundDevice::Format() const
{
	return fFormat;
}


const gs_audio_format&
BGameSoundDevice::Format(gs_id sound) const
{
	if (sound >= 0 && sound < fSoundCount && fSounds[sound] != NULL)
		return fSounds[sound]->Format();
	return fFormat;
}


int32
BGameSoundDevice::AllocateSound()
{
	for (int32 i = 0; i < fSoundCount; i++) {
		if (fSounds[i] == NULL)
			return i;
	}

	int32 oldCount = fSoundCount;
	fSoundCount += kGrowth;
	GameSoundBuffer** newSounds = new(std::nothrow) GameSoundBuffer*[fSoundCount];
	if (newSounds == NULL) {
		fSoundCount = oldCount;
		return -1;
	}

	for (int32 i = 0; i < oldCount; i++)
		newSounds[i] = fSounds[i];
	for (int32 i = oldCount; i < fSoundCount; i++)
		newSounds[i] = NULL;

	delete[] fSounds;
	fSounds = newSounds;

	return oldCount;
}


status_t
BGameSoundDevice::CreateBuffer(gs_id* sound, const gs_audio_format* format,
	const void* data, int64 frames)
{
	if (sound == NULL || format == NULL)
		return B_BAD_VALUE;

	int32 id = AllocateSound();
	if (id < 0)
		return B_NO_MEMORY;

	SimpleSoundBuffer* buffer = new(std::nothrow) SimpleSoundBuffer(format,
		data, frames);
	if (buffer == NULL)
		return B_NO_MEMORY;

	fSounds[id] = buffer;
	*sound = id;
	return B_OK;
}


status_t
BGameSoundDevice::CreateBuffer(gs_id* sound, const void* object,
	const gs_audio_format* format, size_t inBufferFrameCount,
	size_t inBufferCount)
{
	if (sound == NULL || format == NULL)
		return B_BAD_VALUE;

	int32 id = AllocateSound();
	if (id < 0)
		return B_NO_MEMORY;

	StreamingSoundBuffer* buffer = new(std::nothrow) StreamingSoundBuffer(
		format, object, inBufferFrameCount, inBufferCount);
	if (buffer == NULL)
		return B_NO_MEMORY;

	fSounds[id] = buffer;
	*sound = id;
	return B_OK;
}


void
BGameSoundDevice::ReleaseBuffer(gs_id sound)
{
	if (sound < 0 || sound >= fSoundCount)
		return;

	delete fSounds[sound];
	fSounds[sound] = NULL;
}


status_t
BGameSoundDevice::Buffer(gs_id sound, gs_audio_format* format, void*& data)
{
	if (sound < 0 || sound >= fSoundCount || fSounds[sound] == NULL)
		return B_BAD_VALUE;

	*format = fSounds[sound]->Format();
	data = fSounds[sound]->Data();
	return B_OK;
}


bool
BGameSoundDevice::IsPlaying(gs_id sound)
{
	if (sound < 0 || sound >= fSoundCount || fSounds[sound] == NULL)
		return false;
	return fSounds[sound]->IsPlaying();
}


status_t
BGameSoundDevice::StartPlaying(gs_id sound)
{
	if (sound < 0 || sound >= fSoundCount || fSounds[sound] == NULL)
		return B_BAD_VALUE;
	return fSounds[sound]->StartPlaying();
}


status_t
BGameSoundDevice::StopPlaying(gs_id sound)
{
	if (sound < 0 || sound >= fSoundCount || fSounds[sound] == NULL)
		return B_BAD_VALUE;
	return fSounds[sound]->StopPlaying();
}


status_t
BGameSoundDevice::GetAttributes(gs_id sound, gs_attribute* attributes,
	size_t attributeCount)
{
	if (sound < 0 || sound >= fSoundCount || fSounds[sound] == NULL)
		return B_BAD_VALUE;
	return fSounds[sound]->GetAttributes(attributes, attributeCount);
}


status_t
BGameSoundDevice::SetAttributes(gs_id sound, gs_attribute* attributes,
	size_t attributeCount)
{
	if (sound < 0 || sound >= fSoundCount || fSounds[sound] == NULL)
		return B_BAD_VALUE;
	return fSounds[sound]->SetAttributes(attributes, attributeCount);
}


void
BGameSoundDevice::SetInitError(status_t error)
{
	fInitError = error;
}
