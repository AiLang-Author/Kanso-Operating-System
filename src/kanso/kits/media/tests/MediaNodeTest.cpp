#include <gtest/gtest.h>

#include <thread>

#include <Controllable.h>
#include <MediaNode.h>
#include <MediaRoster.h>
#include <OS.h>
#include <ParameterWeb.h>

#include <MediaRosterEx.h>
#include <ServerInterface.h>


namespace {

class TestControllable : public BControllable {
public:
	TestControllable()
		:
		BMediaNode("test controllable"),
		BControllable()
	{
	}

	virtual ~TestControllable()
	{
	}

	using BControllable::SetParameterWeb;

	virtual BMediaAddOn* AddOn(int32*) const
	{
		return NULL;
	}

	virtual status_t GetParameterValue(int32, bigtime_t*, void*, size_t*)
	{
		return B_ERROR;
	}

	virtual void SetParameterValue(int32, bigtime_t, const void*, size_t)
	{
	}
};

}	// namespace


TEST(BMediaRoster, SetProducerRateReachesControlPort)
{
	port_id port = create_port(4, "test producer");
	ASSERT_GT(port, 0);

	media_node producer;
	producer.node = port + 1000;
	producer.port = port;
	producer.kind = B_BUFFER_PRODUCER;

	int32 code = 0;
	int32 numer = 0;
	int32 denom = 0;
	std::thread node([&] {
		producer_set_play_rate_request request;
		port_id ownReplyPort = request.reply_port;
		if (read_port_etc(port, &code, &request, sizeof(request),
				B_RELATIVE_TIMEOUT, 2000000) >= 0) {
			numer = request.numer;
			denom = request.denom;
			producer_set_play_rate_reply reply;
			request.SendReply(B_NOT_ALLOWED, &reply, sizeof(reply));
		}
		request.reply_port = ownReplyPort;
	});

	// Without a media_server the roster reports an error but still sends.
	status_t rosterStatus;
	BMediaRoster* roster = new BPrivate::media::BMediaRosterEx(&rosterStatus);
	status_t status = roster->SetProducerRate(producer, 3, 2);
	node.join();

	EXPECT_EQ(code, (int32)PRODUCER_SET_PLAY_RATE);
	EXPECT_EQ(numer, 3);
	EXPECT_EQ(denom, 2);
	EXPECT_EQ(status, B_NOT_ALLOWED);

	roster->Lock();
	roster->Quit();
	delete_port(port);
}


// A web freed by the second call is freed again by the destructor, and
// glibc aborts.
TEST(BControllable, SettingTheSameWebKeepsIt)
{
	EXPECT_EXIT({
		TestControllable* node = new TestControllable;
		BParameterWeb* web = new BParameterWeb;
		node->SetParameterWeb(web);
		node->SetParameterWeb(web);
		bool kept = node->Web() == web && web->CountGroups() == 0;
		delete node;
		_exit(kept ? 0 : 1);
	}, testing::ExitedWithCode(0), "");
}
