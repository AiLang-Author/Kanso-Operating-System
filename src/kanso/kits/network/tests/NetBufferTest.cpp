#include <gtest/gtest.h>

#include <string.h>

#include <string>
#include <vector>

#include <Message.h>
#include <NetBuffer.h>


static void
ExpectAppendedBytesMatch(const BMessage& message)
{
	ssize_t size = message.FlattenedSize();
	ASSERT_GT(size, 0);
	std::vector<char> expected(size);
	ASSERT_EQ(message.Flatten(expected.data(), size), B_OK);

	BNetBuffer buffer(size);
	ASSERT_EQ(buffer.AppendMessage(message), B_OK);
	ASSERT_EQ(buffer.Size(), (size_t)size);
	EXPECT_EQ(memcmp(buffer.Data(), expected.data(), size), 0);
}


TEST(NET_NetBuffer, AppendSmallMessage)
{
	BMessage message(0x42);
	message.AddInt32("n", 7);
	ASSERT_LE(message.FlattenedSize(), 2048);
	ExpectAppendedBytesMatch(message);
}


// Over 2048 bytes AppendMessage flattens into a heap buffer.
TEST(NET_NetBuffer, AppendLargeMessage)
{
	BMessage message(0x42);
	message.AddString("text", std::string(4096, 'x').c_str());
	ASSERT_GT(message.FlattenedSize(), 2048);
	ExpectAppendedBytesMatch(message);
}
