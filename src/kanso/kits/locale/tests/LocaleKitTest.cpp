#include <gtest/gtest.h>

#include <FormattingConventions.h>
#include <Language.h>
#include <String.h>
#include <TimeZone.h>


TEST(BFormattingConventions, CopyKeepsDateTimeFormats)
{
	BFormattingConventions original("en_US");
	original.SetExplicitDateTimeFormat(B_SHORT_DATE_FORMAT,
		B_SHORT_TIME_FORMAT, "yyyy/MM/dd HH-mm");

	BFormattingConventions copy(original);
	BString format;
	ASSERT_EQ(copy.GetDateTimeFormat(B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT,
		format), B_OK);
	EXPECT_STREQ(format.String(), "yyyy/MM/dd HH-mm");
	EXPECT_TRUE(copy == original);
}


TEST(BFormattingConventions, EqualityComparesDateTimeFormats)
{
	BFormattingConventions first("en_US");
	BFormattingConventions second("en_US");
	EXPECT_TRUE(first == second);

	second.SetExplicitDateTimeFormat(B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT,
		"yyyy/MM/dd HH-mm");
	EXPECT_FALSE(first == second);
}
