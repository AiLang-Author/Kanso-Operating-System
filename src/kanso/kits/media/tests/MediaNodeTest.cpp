#include <gtest/gtest.h>

#include <string.h>

#include <thread>

#include <BufferProducer.h>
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

	status_t HandleNodeMessage(int32 code, const void* data, size_t size)
	{
		return BMediaNode::HandleMessage(code, data, size);
	}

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


namespace {

// Answers the port of a node that has one connected input and one connected
// output, or one free one of each.
class FakeNode {
public:
	FakeNode(bool connected)
		:
		fConnected(connected),
		fPort(create_port(4, "fake node")),
		fThread([this] { _Run(); })
	{
	}

	~FakeNode()
	{
		write_port(fPort, 0, NULL, 0);
		fThread.join();
		delete_port(fPort);
	}

	media_node Node() const
	{
		media_node node;
		node.node = fPort + 1000;
		node.port = fPort;
		node.kind = B_BUFFER_PRODUCER | B_BUFFER_CONSUMER;
		return node;
	}

private:
	void _Run()
	{
		char data[B_MEDIA_MESSAGE_SIZE];
		int32 code;
		while (read_port(fPort, &code, data, sizeof(data)) >= 0 && code != 0) {
			if (code == CONSUMER_GET_NEXT_INPUT) {
				auto request = (consumer_get_next_input_request*)data;
				consumer_get_next_input_reply reply;
				reply.cookie = request->cookie + 1;
				if (fConnected)
					reply.input.source.port = fPort;
				request->SendReply(request->cookie == 0 ? B_OK : B_ERROR,
					&reply, sizeof(reply));
			} else if (code == PRODUCER_GET_NEXT_OUTPUT) {
				auto request = (producer_get_next_output_request*)data;
				producer_get_next_output_reply reply;
				reply.cookie = request->cookie + 1;
				if (fConnected)
					reply.output.destination.port = fPort;
				request->SendReply(request->cookie == 0 ? B_OK : B_ERROR,
					&reply, sizeof(reply));
			} else if (code == CONSUMER_DISPOSE_INPUT_COOKIE) {
				auto request = (consumer_dispose_input_cookie_request*)data;
				consumer_dispose_input_cookie_reply reply;
				request->SendReply(B_OK, &reply, sizeof(reply));
			} else if (code == PRODUCER_DISPOSE_OUTPUT_COOKIE) {
				auto request = (producer_dispose_output_cookie_request*)data;
				producer_dispose_output_cookie_reply reply;
				request->SendReply(B_OK, &reply, sizeof(reply));
			}
		}
	}

	bool		fConnected;
	port_id		fPort;
	std::thread	fThread;
};

}	// namespace


TEST(BMediaRoster, ZeroCapacityWritesNothing)
{
	status_t rosterStatus;
	BMediaRoster* roster = new BPrivate::media::BMediaRosterEx(&rosterStatus);
	FakeNode freeNode(false);
	FakeNode connectedNode(true);

	for (int32 capacity = 0; capacity <= 1; capacity++) {
		media_input inputs[3];
		media_output outputs[3];
		for (int32 i = 0; i < 3; i++) {
			strcpy(inputs[i].name, "untouched");
			strcpy(outputs[i].name, "untouched");
		}

		int32 count = -1;
		EXPECT_EQ(roster->GetFreeInputsFor(freeNode.Node(), &inputs[0],
			capacity, &count), B_OK);
		EXPECT_EQ(count, capacity);
		EXPECT_EQ(roster->GetConnectedInputsFor(connectedNode.Node(),
			&inputs[1], capacity, &count), B_OK);
		EXPECT_EQ(count, capacity);
		EXPECT_EQ(roster->GetAllInputsFor(freeNode.Node(), &inputs[2],
			capacity, &count), B_OK);
		EXPECT_EQ(count, capacity);

		EXPECT_EQ(roster->GetFreeOutputsFor(freeNode.Node(), &outputs[0],
			capacity, &count), B_OK);
		EXPECT_EQ(count, capacity);
		EXPECT_EQ(roster->GetConnectedOutputsFor(connectedNode.Node(),
			&outputs[1], capacity, &count), B_OK);
		EXPECT_EQ(count, capacity);
		EXPECT_EQ(roster->GetAllOutputsFor(freeNode.Node(), &outputs[2],
			capacity, &count), B_OK);
		EXPECT_EQ(count, capacity);

		for (int32 i = 0; i < 3; i++) {
			EXPECT_EQ(strcmp(inputs[i].name, "untouched") == 0, capacity == 0);
			EXPECT_EQ(strcmp(outputs[i].name, "untouched") == 0, capacity == 0);
		}
	}

	roster->Lock();
	roster->Quit();
}


TEST(BMediaRoster, NodeAttributesOfAnUnhelpfulNode)
{
	status_t rosterStatus;
	BMediaRoster* roster = new BPrivate::media::BMediaRosterEx(&rosterStatus);
	port_id port = create_port(4, "attribute node");
	media_node node;
	node.node = port + 1000;
	node.port = port;
	node.kind = B_BUFFER_PRODUCER;

	// first an error, then more attributes than there is room for
	for (int32 round = 0; round < 2; round++) {
		area_id area = -1;
		std::thread answer([&] {
			int32 code;
			char data[B_MEDIA_MESSAGE_SIZE];
			if (read_port_etc(port, &code, data, sizeof(data),
					B_RELATIVE_TIMEOUT, 2000000) < 0) {
				return;
			}
			auto request = (node_get_attributes_for_request*)data;
			area = request->area;
			node_get_attributes_for_reply reply;
			reply.filled_count = 1000;
			request->SendReply(round == 0 ? B_NOT_ALLOWED : B_OK, &reply,
				sizeof(reply));
		});

		media_node_attribute attributes[3];
		attributes[2].what = 0x55;
		ssize_t count = roster->GetNodeAttributesFor(node, attributes, 2);
		answer.join();

		EXPECT_EQ(count, round == 0 ? (ssize_t)B_NOT_ALLOWED : 2);
		EXPECT_EQ(attributes[2].what, 0x55);
		area_info info;
		EXPECT_GE(area, 0);
		EXPECT_NE(get_area_info(area, &info), B_OK);
	}

	roster->Lock();
	roster->Quit();
	delete_port(port);
}


TEST(BMediaNode, UnusableAttributeAreaIsAnswered)
{
	TestControllable* node = new TestControllable;
	node_get_attributes_for_request request;
	request.count = 1;
	request.area = -1;
	EXPECT_EQ(node->HandleNodeMessage(NODE_GET_ATTRIBUTES_FOR, &request,
		sizeof(request)), B_OK);

	int32 code;
	node_get_attributes_for_reply reply;
	EXPECT_GE(read_port_etc(request.reply_port, &code, &reply, sizeof(reply),
		B_RELATIVE_TIMEOUT, 200000), 0);
	EXPECT_NE(reply.result, B_OK);
	delete node;
}


namespace {

class TestProducer : public BBufferProducer {
public:
	TestProducer()
		:
		BMediaNode("test producer"),
		BBufferProducer(B_MEDIA_RAW_AUDIO)
	{
	}

	virtual ~TestProducer()
	{
	}

	using BBufferProducer::FindSeekTag;

	virtual BMediaAddOn* AddOn(int32*) const
	{
		return NULL;
	}

	virtual status_t FormatSuggestionRequested(media_type, int32,
		media_format*)
	{
		return B_ERROR;
	}

	virtual status_t FormatProposal(const media_source&, media_format*)
	{
		return B_ERROR;
	}

	virtual status_t FormatChangeRequested(const media_source&,
		const media_destination&, media_format*, int32*)
	{
		return B_ERROR;
	}

	virtual status_t GetNextOutput(int32*, media_output*)
	{
		return B_ERROR;
	}

	virtual status_t DisposeOutputCookie(int32)
	{
		return B_OK;
	}

	virtual status_t SetBufferGroup(const media_source&, BBufferGroup*)
	{
		return B_ERROR;
	}

	virtual status_t PrepareToConnect(const media_source&,
		const media_destination&, media_format*, media_source*, char*)
	{
		return B_ERROR;
	}

	virtual void Connect(status_t, const media_source&,
		const media_destination&, const media_format&, char*)
	{
	}

	virtual void Disconnect(const media_source&, const media_destination&)
	{
	}

	virtual void LateNoticeReceived(const media_source&, bigtime_t, bigtime_t)
	{
	}

	virtual void EnableOutput(const media_source&, bool, int32*)
	{
	}
};

}	// namespace


TEST(BBufferProducer, FindSeekTagWithoutFlags)
{
	port_id port = create_port(4, "seeking consumer");
	std::thread answer([&] {
		int32 code;
		char data[B_MEDIA_MESSAGE_SIZE];
		if (read_port_etc(port, &code, data, sizeof(data), B_RELATIVE_TIMEOUT,
				2000000) < 0) {
			return;
		}
		auto request = (consumer_seek_tag_requested_request*)data;
		consumer_seek_tag_requested_reply reply;
		reply.tagged_time = 1234;
		reply.flags = 5;
		request->SendReply(B_OK, &reply, sizeof(reply));
	});

	TestProducer* producer = new TestProducer;
	media_destination destination(port, 1);
	media_seek_tag tag;
	bigtime_t time = 0;
	EXPECT_EQ(producer->FindSeekTag(destination, 1000, &tag, &time), B_OK);
	EXPECT_EQ(time, 1234);
	answer.join();
	delete producer;
	delete_port(port);
}
