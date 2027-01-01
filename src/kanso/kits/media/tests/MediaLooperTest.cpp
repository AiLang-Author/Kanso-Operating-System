#include <gtest/gtest.h>

#include <MediaEventLooper.h>
#include <OS.h>
#include <TimedEventQueue.h>


namespace {

class TestLooper : public BMediaEventLooper {
public:
	TestLooper()
		:
		BMediaNode("test looper"),
		BMediaEventLooper()
	{
	}

	virtual ~TestLooper()
	{
		Quit();
	}

	using BMediaEventLooper::RealTimeQueue;
	using BMediaEventLooper::Run;
	using BMediaEventLooper::RunState;
	using BMediaEventLooper::B_STOPPED;

	virtual BMediaAddOn* AddOn(int32*) const
	{
		return NULL;
	}

	virtual void HandleEvent(const media_timed_event*, bigtime_t, bool)
	{
		fHandled++;
	}

	int32 fHandled = 0;
};

}	// namespace


// Another thread may take the event the looper is waiting for.
TEST(BMediaEventLooper, KeepsRunningWhenTheEventIsGone)
{
	TestLooper* node = new TestLooper;
	node->RealTimeQueue()->AddEvent(media_timed_event(system_time() + 200000,
		BTimedEventQueue::B_HARDWARE));
	node->Run();
	snooze(100000);
	EXPECT_EQ(node->RunState(), TestLooper::B_STOPPED);
	node->RealTimeQueue()->FlushEvents(0, BTimedEventQueue::B_ALWAYS);
	snooze(200000);
	EXPECT_EQ(node->RunState(), TestLooper::B_STOPPED);
	EXPECT_EQ(node->fHandled, 0);
	delete node;
}
