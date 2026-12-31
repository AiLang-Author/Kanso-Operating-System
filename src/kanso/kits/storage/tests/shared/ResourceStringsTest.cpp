#include <gtest/gtest.h>

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <Entry.h>
#include <File.h>
#include <Resources.h>
#include <ResourceStrings.h>
#include <String.h>
#include <TypeConstants.h>


namespace {

class BResourceStringsTest : public testing::Test {
protected:
	virtual void SetUp()
	{
		strcpy(fPath, "/tmp/resource-strings-XXXXXX");
		int fd = mkstemp(fPath);
		ASSERT_GE(fd, 0);
		close(fd);

		BFile file(fPath, B_READ_WRITE);
		BResources resources;
		ASSERT_EQ(resources.SetTo(&file, true), B_OK);
		ASSERT_EQ(resources.AddResource(B_STRING_TYPE, 7, "seven", 6), B_OK);
		ASSERT_EQ(resources.AddResource(B_STRING_TYPE, -5, "minus", 6), B_OK);
		ASSERT_EQ(resources.AddResource(B_STRING_TYPE, 100, "hundred", 8),
			B_OK);
		AddMoreResources(resources);
		ASSERT_EQ(resources.Sync(), B_OK);
		ASSERT_EQ(get_ref_for_path(fPath, &fRef), B_OK);
	}

	virtual void AddMoreResources(BResources& resources)
	{
	}

	virtual void TearDown()
	{
		unlink(fPath);
	}

	char		fPath[64];
	entry_ref	fRef;
};

}	// namespace


TEST_F(BResourceStringsTest, NegativeIDsAreFound)
{
	BResourceStrings strings(fRef);
	ASSERT_EQ(strings.InitCheck(), B_OK);
	EXPECT_STREQ(strings.FindString(7), "seven");
	EXPECT_STREQ(strings.FindString(100), "hundred");
	EXPECT_STREQ(strings.FindString(-5), "minus");
	EXPECT_EQ(strings.FindString(-4), nullptr);

	BString* copy = strings.NewString(-5);
	ASSERT_NE(copy, nullptr);
	EXPECT_STREQ(copy->String(), "minus");
	delete copy;
}


TEST_F(BResourceStringsTest, FileIsKnownForTheApplicationToo)
{
	BResourceStrings strings(fRef);
	entry_ref ref;
	ASSERT_EQ(strings.GetStringFile(&ref), B_OK);
	EXPECT_EQ(ref, fRef);

	BResourceStrings application;
	if (application.InitCheck() != B_OK)
		GTEST_SKIP() << "this program has no resources to read";
	EXPECT_EQ(application.GetStringFile(&ref), B_OK);
}


namespace {

class BResourceStringsEmptyTest : public BResourceStringsTest {
protected:
	virtual void AddMoreResources(BResources& resources)
	{
		ASSERT_EQ(resources.AddResource(B_STRING_TYPE, 8, "", 0), B_OK);
	}
};

}	// namespace


TEST_F(BResourceStringsEmptyTest, EmptyResourceIsAnEmptyString)
{
	BResourceStrings strings(fRef);
	ASSERT_EQ(strings.InitCheck(), B_OK);
	EXPECT_STREQ(strings.FindString(8), "");
	EXPECT_EQ(strings.FindString(9), nullptr);
	EXPECT_STREQ(strings.FindString(7), "seven");

	BString* copy = strings.NewString(8);
	ASSERT_NE(copy, nullptr);
	EXPECT_EQ(copy->Length(), 0);
	delete copy;
}
