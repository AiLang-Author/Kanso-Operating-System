// Value classes of the Interface Kit. Needs no app_server.
#include <gtest/gtest.h>

#include <malloc.h>

#include <Region.h>
#include <Shape.h>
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
