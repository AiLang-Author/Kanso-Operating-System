// BMediaRoster::Connect() against a media server and a node that only answer
// what it asks.
#include <gtest/gtest.h>

#include <string.h>

#include <functional>
#include <thread>

#include <MediaRoster.h>
#include <OS.h>

#include <MediaMisc.h>
#include <MediaRosterEx.h>
#include <ServerInterface.h>
#include <kanso/ipc/Service.h>

#include "../../support/tests/PrivateServices.h"


namespace {

class PortThread {
public:
	typedef std::function<bool(int32, const void*)> Handler;

	PortThread(const char* name, Handler handler)
		:
		fPort(create_port(16, name)),
		fPublished(kanso_publish_port(fPort, name)),
		fThread([this, handler] {
			char data[B_MEDIA_MESSAGE_SIZE];
			int32 code;
			while (read_port(fPort, &code, data, sizeof(data)) >= 0
				&& code != 0) {
				if (!handler(code, data)) {
					reply_data reply;
					((const request_data*)data)->SendReply(B_ERROR, &reply,
						sizeof(reply));
				}
			}
		})
	{
	}

	~PortThread()
	{
		write_port(fPort, 0, NULL, 0);
		fThread.join();
		delete_port(fPort);
	}

	port_id Port() const
	{
		return fPort;
	}

private:
	port_id		fPort;
	status_t	fPublished;
	std::thread	fThread;
};


struct Seen {
	bool		connectCalled = false;
	status_t	connectError = B_OK;
	port_id		connectDestination = -1;
	char		connectName[B_MEDIA_NAME_LENGTH] = {};
	bool		enableCalled = false;
	bool		enabled = true;
	int32		enabledSource = -1;
};


bool
ServerAnswer(int32 code, const void* data)
{
	if (code == SERVER_NODE_ID_FOR) {
		auto request = (const server_node_id_for_request*)data;
		server_node_id_for_reply reply;
		reply.node_id = request->port;
		request->SendReply(B_OK, &reply, sizeof(reply));
		return true;
	}
	if (code == SERVER_GET_NODE_FOR) {
		auto request = (const server_get_node_for_request*)data;
		server_get_node_for_reply reply;
		reply.clone.node = request->node_id;
		reply.clone.port = request->node_id;
		reply.clone.kind = B_BUFFER_PRODUCER | B_BUFFER_CONSUMER;
		request->SendReply(B_OK, &reply, sizeof(reply));
		return true;
	}
	return false;
}


bool
NodeAnswer(Seen& seen, bool refuse, int32 code, const void* data)
{
	switch (code) {
		case PRODUCER_FORMAT_PROPOSAL:
		{
			auto request = (const producer_format_proposal_request*)data;
			producer_format_proposal_reply reply;
			reply.format = request->format;
			request->SendReply(B_OK, &reply, sizeof(reply));
			return true;
		}
		case CONSUMER_ACCEPT_FORMAT:
		{
			auto request = (const consumer_accept_format_request*)data;
			consumer_accept_format_reply reply;
			reply.format = request->format;
			request->SendReply(B_OK, &reply, sizeof(reply));
			return true;
		}
		case PRODUCER_PREPARE_TO_CONNECT:
		{
			auto request = (const producer_prepare_to_connect_request*)data;
			producer_prepare_to_connect_reply reply;
			reply.format = request->format;
			reply.out_source = request->source;
			strcpy(reply.name, "from the producer");
			request->SendReply(B_OK, &reply, sizeof(reply));
			return true;
		}
		case CONSUMER_CONNECTED:
		{
			auto request = (const consumer_connected_request*)data;
			consumer_connected_reply reply;
			if (!refuse)
				reply.input = request->input;
			request->SendReply(refuse ? B_NOT_ALLOWED : B_OK, &reply,
				sizeof(reply));
			return true;
		}
		case PRODUCER_CONNECT:
		{
			auto request = (const producer_connect_request*)data;
			seen.connectCalled = true;
			seen.connectError = request->error;
			seen.connectDestination = request->destination.port;
			strlcpy(seen.connectName, request->name,
				sizeof(seen.connectName));
			producer_connect_reply reply;
			strcpy(reply.name, "connected");
			request->SendReply(B_OK, &reply, sizeof(reply));
			return true;
		}
		case PRODUCER_ENABLE_OUTPUT:
		{
			auto command = (const producer_enable_output_command*)data;
			seen.enableCalled = true;
			seen.enabled = command->enabled;
			seen.enabledSource = command->source.id;
			return true;
		}
	}
	return false;
}


status_t
Connect(Seen& seen, bool refuse, uint32 flags)
{
	PortThread server(MEDIA_SERVER_PORT_NAME, ServerAnswer);
	PortThread node("test node", [&](int32 code, const void* data) {
		return NodeAnswer(seen, refuse, code, data);
	});

	status_t rosterStatus;
	BMediaRoster* roster = new BPrivate::media::BMediaRosterEx(&rosterStatus);

	media_source source;
	source.port = node.Port();
	source.id = 7;
	media_destination destination;
	destination.port = node.Port();
	destination.id = 8;
	media_format format;
	format.type = B_MEDIA_RAW_AUDIO;
	media_output output;
	media_input input;
	status_t status = roster->Connect(source, destination, &format, &output,
		&input, flags);

	roster->Lock();
	roster->Quit();
	return status;
}

}	// namespace


TEST(BMediaRoster, ProducerHearsOfARefusedConnection)
{
	if (!PrivateServices::IsPrivate())
		GTEST_SKIP() << "no private namespace";

	Seen seen;
	EXPECT_EQ(Connect(seen, true, 0), B_NOT_ALLOWED);
	EXPECT_TRUE(seen.connectCalled);
	EXPECT_EQ(seen.connectError, B_NOT_ALLOWED);
	EXPECT_GT(seen.connectDestination, 0);
	EXPECT_STREQ(seen.connectName, "from the producer");
}


TEST(BMediaRoster, MutedConnectionDisablesTheOutput)
{
	if (!PrivateServices::IsPrivate())
		GTEST_SKIP() << "no private namespace";

	Seen open;
	EXPECT_EQ(Connect(open, false, 0), B_OK);
	EXPECT_FALSE(open.enableCalled);

	Seen muted;
	EXPECT_EQ(Connect(muted, false, BMediaRoster::B_CONNECT_MUTED), B_OK);
	EXPECT_TRUE(muted.enableCalled);
	EXPECT_FALSE(muted.enabled);
	EXPECT_EQ(muted.enabledSource, 7);
}
