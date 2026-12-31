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
