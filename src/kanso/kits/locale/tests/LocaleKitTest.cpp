#include <gtest/gtest.h>

#include <FormattingConventions.h>
#include <Language.h>
#include <RelativeDateTimeFormat.h>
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


TEST(BFormattingConventions, Use24HourClockGivesTheSameAnswerTwice)
{
	BFormattingConventions german("de_DE");
	EXPECT_TRUE(german.Use24HourClock());
	EXPECT_TRUE(german.Use24HourClock());

	BFormattingConventions american("en_US");
	EXPECT_FALSE(american.Use24HourClock());
	EXPECT_FALSE(american.Use24HourClock());
}


TEST(BFormattingConventions, ClockChangeReachesDateTimeFormats)
{
	BFormattingConventions conventions("en_US");
	BString before;
	ASSERT_EQ(conventions.GetDateTimeFormat(B_SHORT_DATE_FORMAT,
		B_SHORT_TIME_FORMAT, before), B_OK);

	conventions.SetExplicitUse24HourClock(true);
	EXPECT_TRUE(conventions.Use24HourClock());
	BString during;
	ASSERT_EQ(conventions.GetDateTimeFormat(B_SHORT_DATE_FORMAT,
		B_SHORT_TIME_FORMAT, during), B_OK);
	EXPECT_STRNE(before.String(), during.String());

	conventions.UnsetExplicitUse24HourClock();
	EXPECT_FALSE(conventions.Use24HourClock());
	BString after;
	ASSERT_EQ(conventions.GetDateTimeFormat(B_SHORT_DATE_FORMAT,
		B_SHORT_TIME_FORMAT, after), B_OK);
	EXPECT_STREQ(before.String(), after.String());
}


TEST(BTimeZone, SetToReplacesTheID)
{
	BTimeZone zone("Europe/Berlin");
	ASSERT_EQ(zone.InitCheck(), B_OK);
	EXPECT_STREQ(zone.ID().String(), "Europe/Berlin");

	BLanguage language("de");
	EXPECT_EQ(zone.SetLanguage(&language), B_OK);
	EXPECT_STREQ(zone.ID().String(), "Europe/Berlin");

	EXPECT_EQ(zone.SetTo("Asia/Tokyo"), B_OK);
	EXPECT_STREQ(zone.ID().String(), "Asia/Tokyo");
}


// The fields in the table are named after a week, but ICU steps whole days and
// weeks for them.
TEST(BRelativeDateTimeFormat, CountsWholeDaysAndWeeks)
{
	BRelativeDateTimeFormat format(BLanguage("en"),
		BFormattingConventions("en_US"));
	const time_t kDay = 24 * 60 * 60;
	const struct {
		time_t		offset;
		const char*	text;
	} kTests[] = {
		{ -3 * kDay - 60, "3 days ago" },
		{ -6 * kDay - 60, "6 days ago" },
		{ -15 * kDay - 60, "2 weeks ago" },
		{ 3 * kDay + 60, "in 3 days" },
	};
	for (const auto& test : kTests) {
		BString text;
		ASSERT_EQ(format.Format(text, time(NULL) + test.offset), B_OK);
		EXPECT_STREQ(text.String(), test.text);
	}
}
