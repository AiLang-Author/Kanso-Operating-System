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
