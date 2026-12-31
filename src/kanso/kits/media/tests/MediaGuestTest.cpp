// Needs a running app_server, registrar and PipeWire.
#include <gtest/gtest.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <new>

#include <Controllable.h>
#include <MediaAddOn.h>
#include <MediaRecorder.h>
#include <OS.h>
#include <image.h>


static std::atomic<int64> sLiveBytes(0);


void*
operator new(size_t size)
{
	void* memory = malloc(size);
	if (memory == NULL)
		abort();
	sLiveBytes += malloc_usable_size(memory);
	return memory;
}


void
operator delete(void* memory) noexcept
{
	if (memory != NULL)
		sLiveBytes -= malloc_usable_size(memory);
	free(memory);
}


void
operator delete(void* memory, size_t) noexcept
{
	operator delete(memory);
}


TEST(BMediaRecorder, DisconnectFreesWhatConnectAllocated)
{
	media_format format;
	format.type = B_MEDIA_RAW_AUDIO;
	format.u.raw_audio.frame_rate = 48000;
	format.u.raw_audio.channel_count = 2;
	format.u.raw_audio.format = media_raw_audio_format::B_AUDIO_SHORT;
	format.u.raw_audio.byte_order = B_MEDIA_HOST_ENDIAN;
	format.u.raw_audio.buffer_size = 4096;

	int64 before = 0;
	for (int32 i = 0; i < 6; i++) {
		// The first rounds may load libraries and fill caches.
		if (i == 2)
			before = sLiveBytes;
		BMediaRecorder recorder("test", B_MEDIA_RAW_AUDIO);
		ASSERT_EQ(recorder.Connect(format), B_OK);
		ASSERT_EQ(recorder.Disconnect(), B_OK);
	}
	EXPECT_EQ(sLiveBytes, before);
}
