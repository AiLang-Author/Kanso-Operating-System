// In-process BLooper once L1–L3 are linked: posts from several threads stay
// in order, and two loopers exchange a synchronous reply.
#include <Looper.h>
#include <Message.h>
#include <MessagePrivate.h>
#include <Messenger.h>
#include <OS.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

class RecordingLooper : public BLooper {
public:
	explicit RecordingLooper(const char* name)
		: BLooper(name)
	{
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what == 'seq ') {
			int32 value = -1;
			if (message->FindInt32("i", &value) == B_OK) {
				std::lock_guard<std::mutex> lock(fLock);
				fOrder.push_back(value);
			}
			return;
		}
		if (message->what == 'ping') {
			BMessage reply('pong');
			reply.AddInt32("n", 42);
			message->SendReply(&reply);
			return;
		}
		BLooper::MessageReceived(message);
	}

	std::mutex fLock;
	std::vector<int32> fOrder;
};

}  // namespace

TEST(L6_Looper, PostsInOrderAndSyncReply)
{
	BMessage::Private::StaticInit();

	RecordingLooper* first = new RecordingLooper("l6-a");
	RecordingLooper* second = new RecordingLooper("l6-b");
	ASSERT_GE(first->Run(), 0);
	ASSERT_GE(second->Run(), 0);

	constexpr int kPosts = 8;
	std::atomic<int> turn{0};
	std::vector<std::thread> threads;
	threads.reserve(kPosts);
	for (int i = 0; i < kPosts; i++) {
		threads.emplace_back([first, &turn, i] {
			while (turn.load() != i)
				std::this_thread::yield();
			BMessage message('seq ');
			message.AddInt32("i", i);
			first->PostMessage(&message);
			turn.fetch_add(1);
		});
	}
	for (std::thread& thread : threads)
		thread.join();

	std::vector<int32> order;
	for (int spin = 0; spin < 50; spin++) {
		{
			std::lock_guard<std::mutex> lock(first->fLock);
			if (first->fOrder.size() >= static_cast<size_t>(kPosts)) {
				order = first->fOrder;
				break;
			}
		}
		snooze(20000);
	}
	ASSERT_EQ(order.size(), static_cast<size_t>(kPosts));
	for (int i = 0; i < kPosts; i++)
		EXPECT_EQ(order[i], i);

	BMessenger toSecond(second);
	BMessage ping('ping');
	BMessage reply;
	ASSERT_EQ(toSecond.SendMessage(&ping, &reply, 3000000, 3000000), B_OK);
	EXPECT_EQ(reply.what, static_cast<uint32>('pong'));
	int32 n = 0;
	EXPECT_EQ(reply.FindInt32("n", &n), B_OK);
	EXPECT_EQ(n, 42);

	BMessenger toFirst(first);
	reply.MakeEmpty();
	ASSERT_EQ(toFirst.SendMessage(&ping, &reply, 3000000, 3000000), B_OK);
	EXPECT_EQ(reply.what, static_cast<uint32>('pong'));

	ASSERT_TRUE(first->Lock());
	first->Quit();
	ASSERT_TRUE(second->Lock());
	second->Quit();
}

namespace {

struct KilledHolder {
	BLooper* looper = nullptr;
	std::atomic<bool> locked{false};
};

status_t
LockThenSleep(void* data)
{
	auto* holder = static_cast<KilledHolder*>(data);
	holder->looper->Lock();
	holder->locked.store(true);
	for (;;)
		snooze(1000000);
	return B_OK;
}

}  // namespace

TEST(L6_Looper, KilledThreadGivesBackLooperLock)
{
	// Conway and NightAndDay kill a worker that draws under the window
	// lock. The worker ends at a cancellation point, often while it holds
	// that lock; ~BApplication then locks the window to quit it.
	BMessage::Private::StaticInit();
	BLooper* looper = new BLooper("l6-killed");
	ASSERT_GE(looper->Run(), 0);

	KilledHolder holder;
	holder.looper = looper;
	thread_id id = spawn_thread(LockThenSleep, "holder", B_NORMAL_PRIORITY,
		&holder);
	ASSERT_GT(id, 0);
	ASSERT_EQ(resume_thread(id), B_OK);
	for (int i = 0; i < 500 && !holder.locked.load(); i++)
		snooze(2000);
	ASSERT_TRUE(holder.locked.load());

	ASSERT_EQ(kill_thread(id), B_OK);
	status_t status = 0;
	wait_for_thread(id, &status);

	ASSERT_EQ(looper->LockWithTimeout(2000000), B_OK);
	looper->Quit();
}
