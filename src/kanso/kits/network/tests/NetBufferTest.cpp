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


TEST(NET_NetBuffer, ArchiveKeepsTheQueue)
{
	// 5 unread bytes in a buffer with other free space than that
	BNetBuffer buffer(64);
	ASSERT_EQ(buffer.AppendData("xxhello", 7), B_OK);
	char skipped[2];
	ASSERT_EQ(buffer.RemoveData(skipped, 2), B_OK);

	BMessage archive;
	ASSERT_EQ(buffer.Archive(&archive), B_OK);

	BArchivable* object = BNetBuffer::Instantiate(&archive);
	ASSERT_NE(object, nullptr);
	BNetBuffer* copy = dynamic_cast<BNetBuffer*>(object);
	ASSERT_NE(copy, nullptr);
	ASSERT_EQ(copy->Size(), (size_t)5);
	EXPECT_EQ(memcmp(copy->Data(), "hello", 5), 0);
	delete object;
}


TEST(NET_NetBuffer, EmptyQueueCanBeArchived)
{
	BNetBuffer buffer(64);
	BMessage archive;
	ASSERT_EQ(buffer.Archive(&archive), B_OK);

	BArchivable* object = BNetBuffer::Instantiate(&archive);
	ASSERT_NE(object, nullptr);
	EXPECT_EQ(dynamic_cast<BNetBuffer*>(object)->Size(), (size_t)0);
	delete object;
}
