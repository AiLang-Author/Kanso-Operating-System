// Value classes of the Interface Kit. Needs no app_server.
#include <gtest/gtest.h>

#include <malloc.h>

#include <GridLayout.h>
#include <GroupLayout.h>
#include <Message.h>
#include <Region.h>
#include <Shape.h>
#include <SpaceLayoutItem.h>
#include <TextView.h>


static void
FillRegion(BRegion& region)
{
	for (int32 i = 0; i < 200; i++)
		region.Include(BRect(i * 10, i * 10, i * 10 + 4, i * 10 + 4));
}


static size_t
HeapInUse()
{
	struct mallinfo2 info = mallinfo2();
	return info.uordblks + info.hblkhd;
}


TEST(BRegion, MoveFromFreesTheOldRectangles)
{
	BRegion target;
	FillRegion(target);

	size_t before = HeapInUse();
	for (int32 i = 0; i < 100; i++) {
		BRegion source;
		FillRegion(source);
		target.MoveFrom(source);
	}
	// 200 rectangles are 3200 bytes, so 100 leaked arrays are over 300000.
	EXPECT_LT(HeapInUse(), before + 50000);
	EXPECT_EQ(target.CountRects(), 200);
}


TEST(BRegion, MoveFromItselfKeepsTheRegion)
{
	BRegion many;
	FillRegion(many);
	many.MoveFrom(many);
	EXPECT_EQ(many.CountRects(), 200);

	BRegion one(BRect(1, 2, 3, 4));
	one.MoveFrom(one);
	EXPECT_EQ(one.CountRects(), 1);
}


TEST(BShape, MoveFromItselfKeepsTheShape)
{
	BShape shape;
	shape.MoveTo(BPoint(1, 1));
	shape.LineTo(BPoint(11, 21));
	BRect bounds = shape.Bounds();

	shape.MoveFrom(shape);
	EXPECT_EQ(shape.Bounds(), bounds);
}


TEST(BShape, MoveFromEmptiesTheOther)
{
	BShape source;
	source.MoveTo(BPoint(1, 1));
	source.LineTo(BPoint(11, 21));
	BRect bounds = source.Bounds();

	BShape target;
	target.MoveFrom(source);
	EXPECT_EQ(target.Bounds(), bounds);
	EXPECT_EQ(source, BShape());
}


TEST(BTextView, CopyRunArrayKeepsTheRuns)
{
	text_run_array* runs = BTextView::AllocRunArray(2);
	ASSERT_NE(runs, nullptr);
	runs->runs[0].offset = 0;
	runs->runs[0].color = (rgb_color){ 10, 20, 30, 255 };
	runs->runs[1].offset = 7;
	runs->runs[1].color = (rgb_color){ 40, 50, 60, 255 };

	text_run_array* copy = BTextView::CopyRunArray(runs);
	ASSERT_NE(copy, nullptr);
	ASSERT_EQ(copy->count, 2);
	EXPECT_EQ(copy->runs[1].offset, 7);
	EXPECT_EQ(copy->runs[1].color, runs->runs[1].color);
	BTextView::FreeRunArray(copy);

	copy = BTextView::CopyRunArray(runs, 1);
	ASSERT_NE(copy, nullptr);
	ASSERT_EQ(copy->count, 3);
	EXPECT_EQ(copy->runs[1].offset, 7);
	BTextView::FreeRunArray(copy);

	copy = BTextView::CopyRunArray(runs, -1);
	ASSERT_NE(copy, nullptr);
	EXPECT_EQ(copy->count, 1);
	BTextView::FreeRunArray(copy);

	EXPECT_EQ(BTextView::CopyRunArray(runs, -3), nullptr);
	BTextView::FreeRunArray(runs);
}


namespace {

template<class Layout>
class OpenLayout : public Layout {
public:
	using Layout::Layout;
	using Layout::ItemArchived;
	using Layout::ItemRemoved;
	using Layout::ItemUnarchived;
};


// What a layout does with an item that never got its layout data.
template<class Layout>
void
TestItemWithoutData(OpenLayout<Layout>* layout, BMessage& archive)
{
	BSpaceLayoutItem* item = BSpaceLayoutItem::CreateGlue();
	ASSERT_EQ(item->LayoutData(), nullptr);
	BMessage into;
	EXPECT_NE(layout->ItemArchived(&into, item, 0), B_OK);
	EXPECT_NE(layout->ItemUnarchived(&archive, item, 0), B_OK);
	layout->ItemRemoved(item, 0);
	delete item;
	delete layout;
}

}	// namespace


TEST(BGridLayout, ItemWithoutLayoutData)
{
	BMessage archive;
	for (int32 value : { 0, 0, 1, 1 })
		archive.AddInt32("BGridLayout:item:dimensions", value);
	TestItemWithoutData(new OpenLayout<BGridLayout>(0.0f, 0.0f), archive);
}


TEST(BGroupLayout, ItemWithoutLayoutData)
{
	BMessage archive;
	archive.AddFloat("BGroupLayout:item:weight", 1);
	TestItemWithoutData(new OpenLayout<BGroupLayout>(B_VERTICAL, 0.0f),
		archive);
}
