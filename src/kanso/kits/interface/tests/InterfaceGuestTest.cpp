// Needs a running app_server and a signed-in session.
#include <gtest/gtest.h>

#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include <Application.h>
#include <ColumnListView.h>
#include <List.h>
#include <Menu.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <Message.h>
#include <OS.h>
#include <ToolTip.h>
#include <ToolTipManager.h>
#include <Window.h>


namespace {

class InterfaceGuestTest : public testing::Test {
protected:
	InterfaceGuestTest()
		:
		fApp("application/x-vnd.Kanso-InterfaceGuestTest")
	{
	}

	void SetUp() override
	{
		ASSERT_EQ(fApp.InitCheck(), B_OK);
	}

	BApplication	fApp;
};

}	// namespace


TEST_F(InterfaceGuestTest, AddRowsToAParentWithoutChildren)
{
	BColumnListView list("list", 0);
	BRow* parent = new BRow;
	list.AddRow(parent);
	BList rows;
	rows.AddItem(new BRow);
	rows.AddItem(new BRow);
	list.AddRows(&rows, -1, parent);
	EXPECT_EQ(list.CountRows(parent), 2);
	list.Clear();
}


TEST_F(InterfaceGuestTest, RowKeepsTheChildrenItAlreadyHas)
{
	BColumnListView list("list", 0);
	BRow* parent = new BRow;
	BRow* child = new BRow;
	list.AddRow(child, parent);
	list.AddRow(parent);
	EXPECT_EQ(list.CountRows(parent), 1);
	EXPECT_EQ(list.RowAt(0, parent), child);

	// Also when it is taken out and put back, on its own or in a list.
	list.RemoveRow(parent);
	BList rows;
	rows.AddItem(parent);
	list.AddRows(&rows, -1, NULL);
	EXPECT_EQ(list.CountRows(parent), 1);
	list.Clear();
}


TEST_F(InterfaceGuestTest, SwapRowsOfTwoParents)
{
	BColumnListView list("list", 0);
	BRow* first = new BRow;
	BRow* second = new BRow;
	list.AddRow(first);
	list.AddRow(second);
	BRow* a[2];
	for (BRow*& row : a)
		list.AddRow(row = new BRow, first);
	BRow* b[3];
	for (BRow*& row : b)
		list.AddRow(row = new BRow, second);

	EXPECT_TRUE(list.SwapRows(0, 2, first, second));
	EXPECT_EQ(list.RowAt(0, first), b[2]);
	EXPECT_EQ(list.RowAt(1, first), a[1]);
	EXPECT_EQ(list.RowAt(0, second), b[0]);
	EXPECT_EQ(list.RowAt(1, second), b[1]);
	EXPECT_EQ(list.RowAt(2, second), a[0]);
	BRow* parent = NULL;
	bool visible;
	list.FindParent(a[0], &parent, &visible);
	EXPECT_EQ(parent, second);

	EXPECT_TRUE(list.SwapRows(0, 1, second, second));
	EXPECT_EQ(list.RowAt(0, second), b[1]);
	EXPECT_EQ(list.RowAt(1, second), b[0]);
	list.Clear();
}


TEST_F(InterfaceGuestTest, ArchivedToolTipKeepsTheText)
{
	BTextToolTip* tip = new BTextToolTip("some text");
	tip->SetSticky(true);
	BMessage archive;
	EXPECT_EQ(tip->Archive(&archive), B_OK);
	tip->ReleaseReference();

	BTextToolTip* copy = BTextToolTip::Instantiate(&archive);
	ASSERT_NE(copy, nullptr);
	ASSERT_NE(copy->View(), nullptr);
	EXPECT_STREQ(copy->Text(), "some text");
	EXPECT_TRUE(copy->IsSticky());
	copy->ReleaseReference();
}
