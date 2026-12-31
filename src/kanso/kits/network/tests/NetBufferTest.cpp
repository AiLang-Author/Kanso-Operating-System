#include <gtest/gtest.h>
#include <NetBuffer.h>
#include <Message.h>

TEST(NET_NetBuffer, AppendMessageDataIsFlattened)
{
	BMessage msg(0x42);
	msg.AddInt32("n", 7);

	ssize_t flatSize = msg.FlattenedSize();
	ASSERT_GT(flatSize, 0);

	BNetBuffer buf(4096);
	ASSERT_EQ(buf.AppendMessage(msg), B_OK);
	EXPECT_GE((ssize_t)buf.Size(), flatSize);
}
