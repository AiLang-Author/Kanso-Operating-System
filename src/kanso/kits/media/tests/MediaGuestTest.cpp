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


static const char kArgumentFile[] = "/tmp/kanso-control-panel-argument";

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


namespace {

class ControlledNode : public BControllable {
public:
	ControlledNode(BMediaAddOn* addOn)
		:
		BMediaNode("test controllable"),
		BControllable(),
		fAddOn(addOn)
	{
	}

	virtual ~ControlledNode()
	{
	}

	using BControllable::StartControlPanel;

	virtual BMediaAddOn* AddOn(int32*) const
	{
		return fAddOn;
	}

	virtual status_t GetParameterValue(int32, bigtime_t*, void*, size_t*)
	{
		return B_ERROR;
	}

	virtual void SetParameterValue(int32, bigtime_t, const void*, size_t)
	{
	}

private:
	BMediaAddOn*	fAddOn;
};

}	// namespace


// The control panel of an add-on is the add-on's own file. Here that is this
// program, and main() writes down the argument it was started with.
TEST(BControllable, ControlPanelGetsTheNodeID)
{
	image_info info;
	int32 cookie = 0;
	do {
		ASSERT_EQ(get_next_image_info(0, &cookie, &info), B_OK);
	} while (info.type != B_APP_IMAGE);

	unlink(kArgumentFile);
	BMediaAddOn addOn(info.id);
	ControlledNode* node = new ControlledNode(&addOn);
	EXPECT_EQ(node->StartControlPanel(NULL), B_OK);

	char expected[64];
	snprintf(expected, sizeof(expected), "node=%d", (int)node->ID());
	char argument[64] = {};
	for (int32 i = 0; i < 100 && argument[0] == '\0'; i++) {
		snooze(50000);
		FILE* file = fopen(kArgumentFile, "r");
		if (file != NULL) {
			if (fgets(argument, sizeof(argument), file) == NULL)
				argument[0] = '\0';
			fclose(file);
		}
	}
	EXPECT_STREQ(argument, expected);
	unlink(kArgumentFile);
	delete node;
}


int
main(int argc, char** argv)
{
	if (argc == 2 && strncmp(argv[1], "--gtest", 7) != 0) {
		FILE* file = fopen(kArgumentFile, "w");
		if (file != NULL) {
			fputs(argv[1], file);
			fclose(file);
		}
		return 0;
	}
	testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
