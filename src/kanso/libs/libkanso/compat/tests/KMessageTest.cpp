// A KMessage read back from its buffer keeps every field. A node monitor
// B_ENTRY_CREATED ends with the "name" string, a variable-size value whose
// end is not padded. The reader once took that as bad data, and Tracker
// never saw a created file.

#include <gtest/gtest.h>

#include <NodeMonitor.h>
#include <kernel/util/KMessage.h>

#include <string.h>

namespace {

int
CountFields(const KMessage& message)
{
	int count = 0;
	KMessageField field;
	while (message.GetNextField(&field) == B_OK)
		count++;
	return count;
}

}  // namespace

TEST(KMessageTest, EntryCreatedReadsBack)
{
	char buffer[1024];
	KMessage message;
	ASSERT_EQ(message.SetTo(buffer, sizeof(buffer), B_NODE_MONITOR), B_OK);
	ASSERT_EQ(message.AddInt32("opcode", B_ENTRY_CREATED), B_OK);
	ASSERT_EQ(message.AddInt32("device", 253), B_OK);
	ASSERT_EQ(message.AddInt64("directory", 18), B_OK);
	ASSERT_EQ(message.AddInt64("node", 126), B_OK);
	ASSERT_EQ(message.AddString("name", "screenshot4.png"), B_OK);

	KMessage copy;
	ASSERT_EQ(copy.SetTo(message.Buffer(), message.ContentSize()), B_OK);
	EXPECT_EQ(CountFields(copy), 5);
	const char* name = NULL;
	ASSERT_EQ(copy.FindString("name", &name), B_OK);
	EXPECT_STREQ(name, "screenshot4.png");
}

TEST(KMessageTest, EveryStringLengthReadsBack)
{
	// Each length lands the end of the last value on a different offset
	// from the alignment boundary.
	for (int length = 1; length <= 16; length++) {
		char text[17];
		memset(text, 'a', sizeof(text));
		text[length] = '\0';

		char buffer[512];
		KMessage message;
		ASSERT_EQ(message.SetTo(buffer, sizeof(buffer), B_NODE_MONITOR), B_OK);
		ASSERT_EQ(message.AddString("name", text), B_OK);

		KMessage copy;
		ASSERT_EQ(copy.SetTo(message.Buffer(), message.ContentSize()), B_OK)
			<< "length " << length;
		const char* name = NULL;
		ASSERT_EQ(copy.FindString("name", &name), B_OK);
		EXPECT_STREQ(name, text);
	}
}
