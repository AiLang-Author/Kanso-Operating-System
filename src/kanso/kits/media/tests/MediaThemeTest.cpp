#include <gtest/gtest.h>

#include <atomic>
#include <thread>

#include <MediaTheme.h>
#include <OS.h>


namespace {

class TestTheme : public BMediaTheme {
public:
	TestTheme(std::atomic<bool>& deleted, sem_id entered = -1)
		:
		BMediaTheme("test", "test"),
		fDeleted(deleted),
		fEntered(entered)
	{
	}

	virtual ~TestTheme()
	{
		fDeleted = true;
	}

	virtual BControl* MakeControlFor(BParameter*)
	{
		return NULL;
	}

protected:
	virtual BView* MakeViewFor(BParameterWeb*, const BRect*)
	{
		std::atomic<bool>& deleted = fDeleted;
		release_sem(fEntered);
		snooze(200000);
		// Not a member: this object may be gone.
		return deleted ? (BView*)1 : NULL;
	}

private:
	std::atomic<bool>&	fDeleted;
	sem_id				fEntered;
};

}	// namespace


TEST(BMediaTheme, GoingBackToTheDefaultDeletesTheTheme)
{
	std::atomic<bool> deleted(false);
	EXPECT_EQ(BMediaTheme::SetPreferredTheme(new TestTheme(deleted)), B_OK);
	EXPECT_FALSE(deleted);
	EXPECT_EQ(BMediaTheme::SetPreferredTheme(NULL), B_OK);
	EXPECT_TRUE(deleted);
	EXPECT_NE(BMediaTheme::PreferredTheme(), nullptr);
}


TEST(BMediaTheme, ThemeStaysWhileItMakesAView)
{
	std::atomic<bool> deleted(false);
	std::atomic<bool> otherDeleted(false);
	sem_id entered = create_sem(0, "making a view");
	BMediaTheme::SetPreferredTheme(new TestTheme(deleted, entered));

	BView* deletedInUse = NULL;
	std::thread maker([&] {
		deletedInUse = BMediaTheme::ViewFor(NULL);
	});
	acquire_sem(entered);
	BMediaTheme::SetPreferredTheme(new TestTheme(otherDeleted));
	maker.join();
	EXPECT_EQ(deletedInUse, nullptr);
	EXPECT_TRUE(deleted);

	BMediaTheme::SetPreferredTheme(NULL);
	delete_sem(entered);
}
