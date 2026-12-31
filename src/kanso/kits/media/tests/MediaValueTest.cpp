// Value classes of the Media Kit. Needs no media server.
#include <gtest/gtest.h>

#include <string.h>

#include <new>

#include <ParameterWeb.h>
#include <TimeCode.h>


TEST(BDiscreteParameter, AddItemWithoutAName)
{
	BParameterWeb web;
	BParameterGroup* group = web.MakeGroup("group");
	BDiscreteParameter* parameter = group->MakeDiscreteParameter(1,
		B_MEDIA_RAW_AUDIO, "name", B_GENERIC);
	ASSERT_NE(parameter, nullptr);

	EXPECT_EQ(parameter->AddItem(5, NULL), B_OK);
	ASSERT_EQ(parameter->CountItems(), 1);
	EXPECT_EQ(parameter->ItemNameAt(0), nullptr);
	EXPECT_EQ(parameter->ItemValueAt(0), 5);
}


TEST(BTimeCode, DefaultObjectIsZero)
{
	alignas(BTimeCode) char memory[sizeof(BTimeCode)];
	memset(memory, 0x55, sizeof(memory));

	BTimeCode* code = new (memory) BTimeCode;
	EXPECT_EQ(code->Hours(), 0);
	EXPECT_EQ(code->Minutes(), 0);
	EXPECT_EQ(code->Seconds(), 0);
	EXPECT_EQ(code->Frames(), 0);
	EXPECT_EQ(code->Type(), B_TIMECODE_DEFAULT);
	code->~BTimeCode();
}


TEST(BTimeCode, GetDataWithoutAType)
{
	BTimeCode code(1, 2, 3, 4);
	int hours, minutes, seconds, frames;
	code.GetData(&hours, &minutes, &seconds, &frames);
	EXPECT_EQ(hours, 1);
	EXPECT_EQ(minutes, 2);
	EXPECT_EQ(seconds, 3);
	EXPECT_EQ(frames, 4);
}
