#include <gtest/gtest.h>

#include <sys/resource.h>
#include <unistd.h>

#include <NetworkAddress.h>
#include <Socket.h>
#include <SocketMessenger.h>


namespace {

// Sets a limit of this process for as long as it exists.
class Limit {
public:
	Limit(int resource, rlim_t value)
		:
		fResource(resource)
	{
		getrlimit((__rlimit_resource)fResource, &fOld);
		struct rlimit limit = fOld;
		limit.rlim_cur = value;
		setrlimit((__rlimit_resource)fResource, &limit);
	}

	~Limit()
	{
		setrlimit((__rlimit_resource)fResource, &fOld);
	}

private:
	int				fResource;
	struct rlimit	fOld;
};

}	// namespace


TEST(BSocketMessenger, SocketThatCannotBeDuplicated)
{
	BSocket socket;
	ASSERT_EQ(socket.Bind(BNetworkAddress("127.0.0.1", (uint16)0), true), B_OK);
	Limit noMoreFiles(RLIMIT_NOFILE, 3);
	BSocketMessenger messenger(socket);
	EXPECT_NE(messenger.InitCheck(), B_OK);
}


// Ended the calling thread.
TEST(BSocketMessenger, ReaderThatCannotBeStarted)
{
	if (geteuid() == 0)
		GTEST_SKIP() << "the limit does not hold for root";
	EXPECT_EXIT({
		alarm(5);
		BSocket socket;
		bool bound = socket.Bind(BNetworkAddress("127.0.0.1", (uint16)0), true) == B_OK;
		Limit noMoreThreads(RLIMIT_NPROC, 0);
		BSocketMessenger messenger(socket);
		_exit(bound && messenger.InitCheck() != B_OK ? 0 : 1);
	}, testing::ExitedWithCode(0), "");
}
