#include <gtest/gtest.h>
#include <NetAddress.h>
#include <arpa/inet.h>

TEST(NET_NetAddress, SetToServicePortNotDoubleSwapped)
{
	BNetAddress addr("127.0.0.1", "tcp", "http");

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	addr.GetAddr(sa);
	EXPECT_EQ(ntohs(sa.sin_port), 80);
}
