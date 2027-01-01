#include <gtest/gtest.h>

#include <string.h>

#include <new>

#include <Message.h>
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


TEST(NET_NetAddress, ArchiveCanBeInstantiated)
{
	BNetAddress address("127.0.0.1", (unsigned short)8080);
	BMessage archive;
	ASSERT_EQ(address.Archive(&archive), B_OK);

	BArchivable* object = BNetAddress::Instantiate(&archive);
	ASSERT_NE(object, nullptr);
	BNetAddress* copy = dynamic_cast<BNetAddress*>(object);
	ASSERT_NE(copy, nullptr);

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	EXPECT_EQ(copy->GetAddr(sa), B_OK);
	EXPECT_EQ(ntohs(sa.sin_port), 8080);
	EXPECT_EQ(ntohl(sa.sin_addr.s_addr), (uint32)INADDR_LOOPBACK);
	delete object;
}


TEST(NET_NetAddress, IncompleteArchiveIsNotInitialized)
{
	alignas(BNetAddress) char memory[sizeof(BNetAddress)];
	memset(memory, 0, sizeof(memory));
		// 0 is B_OK, so an unset status would look like success

	BMessage empty;
	BNetAddress* address = new (memory) BNetAddress(&empty);
	EXPECT_NE(address->InitCheck(), B_OK);
	address->~BNetAddress();
}
