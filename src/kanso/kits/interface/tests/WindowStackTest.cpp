#include <gtest/gtest.h>

#include <Application.h>
#include <Window.h>
#include <WindowStack.h>


// Needs a running app_server and a signed-in session.
TEST(BWindowStack, ServerErrorsReachTheCaller)
{
	BApplication app("application/x-vnd.Kanso-WindowStackTest");
	ASSERT_EQ(app.InitCheck(), B_OK);

	BWindow* first = new BWindow(BRect(50, 50, 250, 150), "first",
		B_TITLED_WINDOW, 0);
	BWindow* second = new BWindow(BRect(300, 50, 500, 150), "second",
		B_TITLED_WINDOW, 0);
	first->Show();
	second->Show();
	first->Sync();
	second->Sync();

	ASSERT_TRUE(first->Lock());
	BWindowStack stack(first);
	EXPECT_EQ(stack.AddWindow(second), B_OK);
	EXPECT_EQ(stack.CountWindows(), 2);
	EXPECT_EQ(stack.AddWindow(second), B_MISMATCHED_VALUES);
	EXPECT_NE(stack.RemoveWindowAt(99), B_OK);

	// The application's port belongs to no window. The error must reach this
	// caller, and must not be left for the next call to read.
	EXPECT_NE(stack.RemoveWindow(BMessenger(be_app)), B_OK);
	EXPECT_EQ(stack.CountWindows(), 2);
	EXPECT_EQ(stack.RemoveWindow(second), B_OK);
	EXPECT_EQ(stack.CountWindows(), 1);

	EXPECT_EQ(stack.AddWindow(second), B_OK);
	EXPECT_EQ(stack.RemoveWindowAt(1), B_OK);
	first->Unlock();

	second->Lock();
	second->Quit();
	first->Lock();
	first->Quit();
}
