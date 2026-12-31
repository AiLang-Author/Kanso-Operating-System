#include <gtest/gtest.h>

#include <string.h>

#include <thread>

#include <Looper.h>
#include <Message.h>
#include <OS.h>
#include <Server.h>

#include <PortLink.h>
#include <ServerProtocol.h>
#include <kanso/ipc/Service.h>

#include "../../support/tests/PrivateServices.h"


port_id _get_looper_port_(const BLooper* looper);


static int32
CountPorts(const char* name)
{
	int32 count = 0;
	int32 cookie = 0;
	port_info info;
	while (get_next_port_info(0, &cookie, &info) == B_OK) {
		if (strcmp(info.name, name) == 0)
			count++;
	}
	return count;
}


// Without a registrar the server cannot register itself, but it has a port.
TEST(BServer, DeletesThePortItCreated)
{
	if (!PrivateServices::IsPrivate())
		GTEST_SKIP() << "no private namespace";

	const int32 before = CountPorts("AppLooperPort");
	status_t error;
	BServer* server = new BServer("application/x-vnd.Kanso-ServerTest", false,
		&error);
	EXPECT_EQ(CountPorts("AppLooperPort"), before + 1);
	server->Lock();
	delete server;
	EXPECT_EQ(CountPorts("AppLooperPort"), before);
}


namespace {

// Stands in for app_server and refuses every application.
class RefusingServer : public BLooper {
public:
	RefusingServer(port_id desktop)
		:
		BLooper("app_server"),
		fDesktop(desktop)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != AS_GET_DESKTOP) {
			BLooper::MessageReceived(message);
			return;
		}
		BMessage reply(B_REPLY);
		reply.AddInt32("port", fDesktop);
		message->SendReply(&reply);
	}

private:
	port_id	fDesktop;
};

}	// namespace


TEST(BServer, InitGUIContextReturnsTheServersError)
{
	if (!PrivateServices::IsPrivate())
		GTEST_SKIP() << "no private namespace";

	port_id desktop = create_port(10, "test desktop");
	RefusingServer* appServer = new RefusingServer(desktop);
	appServer->Run();
	ASSERT_EQ(kanso_publish_port(_get_looper_port_(appServer), "app_server"),
		B_OK);
	std::thread answer([desktop] {
		BPrivate::PortLink link(-1, desktop);
		int32 code;
		port_id client;
		if (link.GetNextMessage(code) == B_OK && code == AS_CREATE_APP
			&& link.Read<port_id>(&client) == B_OK) {
			link.SetSenderPort(client);
			link.StartMessage(B_NO_MEMORY);
			link.Flush();
		}
	});

	status_t error;
	BServer* server = new BServer("application/x-vnd.Kanso-ServerTest", false,
		&error);
	EXPECT_EQ(server->InitGUIContext(), B_NO_MEMORY);
	answer.join();

	appServer->Lock();
	appServer->Quit();
	delete_port(desktop);
}
