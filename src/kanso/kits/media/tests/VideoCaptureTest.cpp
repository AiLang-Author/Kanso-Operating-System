#include <gtest/gtest.h>

#include <sys/resource.h>

#include <Bitmap.h>
#include <OS.h>
#include <VideoCapture.h>

#include "../../support/tests/PrivateServices.h"
#include "FakeCamera.h"


TEST(BVideoCapture, OpenFailsWithoutMemoryForTheFrame)
{
	if (!PrivateServices::IsPrivate())
		GTEST_SKIP() << "no private namespace";
	FakeCamera camera(20000, 20000, false);
	ASSERT_TRUE(camera.IsListening());

	struct rlimit old;
	getrlimit(RLIMIT_AS, &old);
	struct rlimit limit = old;
	limit.rlim_cur = 1024 * 1024 * 1024;
	setrlimit(RLIMIT_AS, &limit);
	{
		BVideoCapture capture("test");
		EXPECT_EQ(capture.Open("video0", 20000, 20000, 30), B_NO_MEMORY);
		EXPECT_EQ(capture.InitCheck(), B_NO_MEMORY);
		EXPECT_FALSE(capture.IsOpen());
	}
	setrlimit(RLIMIT_AS, &old);
}


TEST(BVideoCapture, CurrentFrameChecksTheSizeOfTheBitmap)
{
	if (!PrivateServices::IsPrivate())
		GTEST_SKIP() << "no private namespace";
	FakeCamera camera(64, 48);
	ASSERT_TRUE(camera.IsListening());

	BVideoCapture capture("test");
	ASSERT_EQ(capture.Open("video0", 64, 48, 30), B_OK);
	ASSERT_EQ(capture.Start(), B_OK);

	BBitmap fits(BRect(0, 0, 63, 47), B_RGB32);
	bigtime_t timestamp = 0;
	status_t status = B_WOULD_BLOCK;
	for (int32 i = 0; i < 100 && status == B_WOULD_BLOCK; i++) {
		snooze(20000);
		status = capture.CurrentFrame(&fits, &timestamp);
	}
	EXPECT_EQ(status, B_OK);
	EXPECT_EQ(timestamp, 1000);

	BBitmap small(BRect(0, 0, 63, 46), B_RGB32);
	EXPECT_EQ(capture.CurrentFrame(&small), B_BAD_VALUE);
}
