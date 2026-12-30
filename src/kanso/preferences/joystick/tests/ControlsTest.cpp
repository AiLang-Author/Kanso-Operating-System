/*
 * Copyright 2002-2008, Werner Freytag. All rights reserved.
 * Copyright 2009, Haiku, Inc. All rights reserved.
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT License.
 */
// Prints nothing and returns 0 when every check holds.
#include "../Controls.h"

#include <stdio.h>

static int sFailed = 0;
#define CHECK(x) \
	do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); sFailed++; } } \
	while (0)


int
main()
{
	ControlState state;
	int16 axes[2] = { -32768, 0 };
	state.Reset(axes, 2);
	// An axis that has never moved is not held, whatever it says.
	CHECK(state.Update(axes, 2, 0, 0) == 0);
	axes[0] = 0;
	CHECK(state.Update(axes, 2, 0, 0) == 0);
	axes[0] = 17000;
	CHECK(state.Update(axes, 2, 0, 0) == 2);
	axes[0] = 13000;		// still held: past the release point
	CHECK(state.Update(axes, 2, 0, 0) == 2);
	axes[0] = 11000;
	CHECK(state.Update(axes, 2, 0, 0) == 0);
	axes[0] = -32768;
	CHECK(state.Update(axes, 2, 0, 0) == 1);
	axes[0] = 0;
	CHECK(state.Update(axes, 2, 2, 0)
		== ((uint64)3 << kFirstHat));		// up and right
	CHECK(state.Update(axes, 2, 0, 0x80000001u)
		== (((uint64)0x80000001u) << kFirstButton));

	BMessage map;
	BMessage key(B_KEY_DOWN);
	key.AddInt32("key", 94);
	SetKey(&map, 20, &key);
	key.ReplaceInt32("key", 38);
	SetKey(&map, 3, &key);
	SetKey(&map, 20, &key);
	BMessage found;
	CHECK(FindKey(map, 20, &found) && found.FindInt32("key") == 38);
	SetKey(&map, 20, NULL);
	CHECK(!FindKey(map, 20, &found));
	CHECK(FindKey(map, 3, &found));
	return sFailed != 0;
}
