/*
 * Copyright 2001-2011, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Ingo Weinhold (bonefish@users.sf.net)
 */

//!	Global library initialization/termination routines.


#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

#include <Application.h>
#include <image.h>
#include <AppMisc.h>
#include <LooperList.h>
#include <MessagePrivate.h>
#include <RosterPrivate.h>
#include <TokenSpace.h>


extern void __initialize_locale_kit();


// debugging
//#define DBG(x) x
#define DBG(x)
#define OUT	printf


static void
initialize_forked_child()
{
	DBG(OUT("initialize_forked_child()\n"));

	BMessage::Private::StaticReInitForkedChild();
	BPrivate::gLooperList.InitAfterFork();
	BPrivate::init_team_after_fork();

	// Continuing to use BApplication after forking is not supported.
	if (be_app != NULL)
		be_app = (BApplication*)-1;

	DBG(OUT("initialize_forked_child() done\n"));
}


extern "C" void
initialize_before(image_id)
{
	DBG(OUT("initialize_before()\n"));

	BMessage::Private::StaticInit();
	BRoster::Private::InitBeRoster();

	pthread_atfork(NULL, NULL, initialize_forked_child);

	DBG(OUT("initialize_before() done\n"));
}


extern "C" void
initialize_after(image_id)
{
	DBG(OUT("initialize_after()\n"));

	__initialize_locale_kit();

	DBG(OUT("initialize_after() done\n"));
}


extern "C" void
terminate_after(image_id)
{
	DBG(OUT("terminate_after()\n"));

	if (be_app == (BApplication*)-1)
		debugger("exit() called after fork from a BApplication");

	BRoster::Private::DeleteBeRoster();
	BMessage::Private::StaticCleanup();
	BMessage::Private::StaticCacheCleanup();

	DBG(OUT("terminate_after() done\n"));
}


/* ld.so does not call Kanso's image hooks. Priority 101 runs before global
 * constructors and after global destructors, which is when libbe expects
 * these. The image_id is whichever image contains the hook.
 */
static image_id
libbe_image_id(const void* address)
{
	int32 cookie = 0;
	image_info info;
	const char* pointer = static_cast<const char*>(address);
	while (_get_next_image_info(B_CURRENT_TEAM, &cookie, &info, sizeof(info))
			== B_OK) {
		const char* text = static_cast<const char*>(info.text);
		if (text != nullptr && pointer >= text
			&& pointer < text + info.text_size) {
			return info.id;
		}
		const char* data = static_cast<const char*>(info.data);
		if (data != nullptr && pointer >= data
			&& pointer < data + info.data_size) {
			return info.id;
		}
	}
	return -1;
}


// Priority 102: after gSystemCatalog (init_priority 101), which
// initialize_after fills, and before every default-priority global.
static void libbe_construct() __attribute__((constructor(102)));
static void
libbe_construct()
{
	image_id id = libbe_image_id(
		reinterpret_cast<const void*>(&initialize_before));
	initialize_before(id);
	initialize_after(id);
}


static void libbe_destruct() __attribute__((destructor(101)));
static void
libbe_destruct()
{
	image_id id = libbe_image_id(
		reinterpret_cast<const void*>(&terminate_after));
	terminate_after(id);
}
