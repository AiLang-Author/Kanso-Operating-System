/*
 * Copyright 2005-2009, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */

/**	Manages all available physical screens */


#include "ScreenManager.h"

#include "Screen.h"
#include "ServerConfig.h"

#include "LinuxFBHWInterface.h"
#include "LinuxKMSHWInterface.h"

#include <Autolock.h>

#include <errno.h>
#include <linux/netlink.h>
#include <poll.h>
#include <stdio.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <new>

using std::nothrow;


ScreenManager* gScreenManager;


class ScreenChangeListener : public HWInterfaceListener {
public:
								ScreenChangeListener(ScreenManager& manager,
									Screen* screen);

private:
virtual	void					ScreenChanged(HWInterface* interface);
virtual	void					MonitorsChanged(HWInterface* interface);

			ScreenManager&		fManager;
			Screen*				fScreen;
};


ScreenChangeListener::ScreenChangeListener(ScreenManager& manager,
	Screen* screen)
	:
	fManager(manager),
	fScreen(screen)
{
}


void
ScreenChangeListener::ScreenChanged(HWInterface* interface)
{
	fManager.ScreenChanged(fScreen);
}


void
ScreenChangeListener::MonitorsChanged(HWInterface* interface)
{
	fManager.CheckMonitors();
}


ScreenManager::ScreenManager()
	:
	BLooper("screen manager"),
	fScreenList(4),
	fEvents(-1),
	fWake(-1)
{
	_ScanDrivers();
	_StartWatching();
}


ScreenManager::~ScreenManager()
{
}


Screen*
ScreenManager::ScreenAt(int32 index) const
{
	if (!IsLocked())
		debugger("Called ScreenManager::ScreenAt() without lock!");

	screen_item* item = fScreenList.ItemAt(index);
	if (item != NULL)
		return item->screen.Get();

	return NULL;
}


int32
ScreenManager::CountScreens() const
{
	if (!IsLocked())
		debugger("Called ScreenManager::CountScreens() without lock!");

	return fScreenList.CountItems();
}


status_t
ScreenManager::AcquireScreens(ScreenOwner* owner, int32* wishList,
	int32 wishCount, const char* target, bool force, ScreenList& list)
{
	BAutolock locker(this);
	int32 added = 0;

	// TODO: don't ignore the wish list

	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);

		if (item->owner == NULL && list.AddItem(item->screen.Get())) {
			item->owner = owner;
			added++;
		}
	}

	if (added == 0 && target != NULL) {
		// Remote screens were the Kanso remote backend. There is one
		// framebuffer. A target that did not match a free screen is missing.
		(void)owner;
		(void)force;
		return B_ENTRY_NOT_FOUND;
	}

	return added > 0 ? B_OK : B_ENTRY_NOT_FOUND;
}


void
ScreenManager::ReleaseScreens(ScreenList& list)
{
	BAutolock locker(this);

	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);

		for (int32 j = 0; j < list.CountItems(); j++) {
			Screen* screen = list.ItemAt(j);

			if (item->screen.Get() == screen)
				item->owner = NULL;
		}
	}
}


void
ScreenManager::ScreenChanged(Screen* screen)
{
	BAutolock locker(this);

	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);
		if (item->screen.Get() == screen)
			item->owner->ScreenChanged(screen);
	}
}


void
ScreenManager::_ScanDrivers()
{
	// KMS owns the card behind fb0. KANSO_HW=fbdev keeps the mapping.
	// A failed KMS init drops master and restores the VT, then fbdev runs.
	const char* hw = getenv("KANSO_HW");
	if (hw == NULL || strcmp(hw, "fbdev") != 0) {
		HWInterface* kms = new(nothrow) LinuxKMSHWInterface();
		if (kms != NULL && _AddHWInterface(kms) != NULL) {
			_AddOtherScreens(kms);
			return;
		}
	}
	_AddHWInterface(new(nothrow) LinuxFBHWInterface());
}


// A monitor that does not come up is left out. The desktop runs on the rest.
void
ScreenManager::_AddOtherScreens(HWInterface* interface)
{
	BObjectList<HWInterface> others(4);
	interface->CreateOtherScreens(others);
	for (int32 i = 0; i < others.CountItems(); i++) {
		HWInterface* other = others.ItemAt(i);
		if (_AddHWInterface(other) != NULL)
			_AddOtherScreens(other);
	}
}


ScreenManager::screen_item*
ScreenManager::_AddHWInterface(HWInterface* interface)
{
	interface->LockExclusiveAccess();

	ObjectDeleter<Screen> screen(
		new(nothrow) Screen(interface, fScreenList.CountItems()));
	if (!screen.IsSet()) {
		delete interface;
		return NULL;
	}

	// The interface is now owned by the screen

	if (screen->Initialize() >= B_OK) {
		screen_item* item = new(nothrow) screen_item;

		if (item != NULL) {
			item->screen.SetTo(screen.Detach());
			item->owner = NULL;
			item->attached = true;
			item->listener.SetTo(
				new(nothrow) ScreenChangeListener(*this, item->screen.Get()));
			if (item->listener.IsSet()
				&& interface->AddListener(item->listener.Get())) {
				if (fScreenList.AddItem(item)) {
					interface->UnlockExclusiveAccess();
					return item;
				}

				interface->RemoveListener(item->listener.Get());
			}

			delete item;
		}
	}

	interface->UnlockExclusiveAccess();
	return NULL;
}


void
ScreenManager::AttachedScreens(ScreenOwner* owner, ScreenList& list)
{
	BAutolock locker(this);
	for (int32 i = 0; i < fScreenList.CountItems(); i++) {
		screen_item* item = fScreenList.ItemAt(i);
		if (item->owner == NULL)
			item->owner = owner;
		if (item->owner == owner && item->attached)
			list.AddItem(item->screen.Get());
	}
}


void
ScreenManager::CheckMonitors()
{
	uint64_t one = 1;
	if (fWake >= 0 && write(fWake, &one, sizeof(one)) < 0)
		fprintf(stderr, "app_server: monitor watch: %s\n", strerror(errno));
}


/*!	The kernel tells when a monitor is plugged in or pulled. */
void
ScreenManager::_StartWatching()
{
	if (fScreenList.CountItems() == 0
		|| !fScreenList.ItemAt(0)->screen->HWInterface()->CanChangeMonitors())
		return;

	fEvents = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
		NETLINK_KOBJECT_UEVENT);
	if (fEvents >= 0) {
		sockaddr_nl address;
		memset(&address, 0, sizeof(address));
		address.nl_family = AF_NETLINK;
		address.nl_groups = 1;
		if (bind(fEvents, (sockaddr*)&address, sizeof(address)) != 0) {
			close(fEvents);
			fEvents = -1;
		}
	}
	fWake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (fWake < 0)
		return;
	thread_id thread = spawn_thread(_WatchEntry, "monitor watch",
		B_NORMAL_PRIORITY, this);
	if (thread >= B_OK)
		resume_thread(thread);
}


int32
ScreenManager::_WatchEntry(void* self)
{
	static_cast<ScreenManager*>(self)->_Watch();
	return B_OK;
}


void
ScreenManager::_Watch()
{
	// A cable that is being plugged in makes several events. Wait until it
	// has been quiet for a moment.
	const int kQuiet = 400;
	bool check = false;
	while (true) {
		pollfd fds[2] = {{fWake, POLLIN, 0}, {fEvents, POLLIN, 0}};
		int ready = poll(fds, 2, check ? kQuiet : -1);
		if (ready < 0 && errno != EINTR)
			return;
		if (ready == 0) {
			check = false;
			_Rescan();
			continue;
		}
		uint64_t count;
		if ((fds[0].revents & POLLIN) != 0
			&& read(fWake, &count, sizeof(count)) > 0)
			check = true;
		if ((fds[1].revents & POLLIN) == 0)
			continue;

		char buffer[4096];
		sockaddr_nl sender;
		socklen_t length = sizeof(sender);
		ssize_t size;
		while ((size = recvfrom(fEvents, buffer, sizeof(buffer) - 1, 0,
				(sockaddr*)&sender, &length)) > 0) {
			length = sizeof(sender);
			// only the kernel has this number
			if (sender.nl_pid != 0)
				continue;
			buffer[size] = '\0';
			for (char* line = buffer; line < buffer + size;
					line += strlen(line) + 1) {
				if (strcmp(line, "SUBSYSTEM=drm") == 0)
					check = true;
			}
		}
		if (size < 0 && errno == ENOBUFS)
			check = true;
	}
}


void
ScreenManager::_Rescan()
{
	ScreenOwner* owner = NULL;
	bool changed = false;
	{
		BAutolock locker(this);
		if (fScreenList.CountItems() == 0)
			return;
		owner = fScreenList.ItemAt(0)->owner;
		// The screen comes back with another check.
		if (owner == NULL || !fScreenList.ItemAt(0)->screen->HWInterface()
				->CanChangeMonitors())
			return;

		int32 count = fScreenList.CountItems();
		// The first one has the Deskbar and the input. It stays.
		for (int32 i = 1; i < count; i++) {
			screen_item* item = fScreenList.ItemAt(i);
			HWInterface* interface = item->screen->HWInterface();
			bool connected = interface->IsMonitorConnected();
			if (connected == item->attached)
				continue;
			if (connected) {
				status_t status = interface->MonitorPluggedIn();
				if (status != B_OK) {
					fprintf(stderr, "app_server: monitor %d: %s\n",
						(int)i + 1, strerror(status));
					continue;
				}
			}
			item->attached = connected;
			changed = true;
		}
		for (int32 i = 0; i < count; i++)
			_AddOtherScreens(fScreenList.ItemAt(i)->screen->HWInterface());
		changed |= fScreenList.CountItems() != count;
	}
	// without the lock: a desktop locks its windows first
	if (changed)
		owner->MonitorsChanged();
}


void
ScreenManager::MessageReceived(BMessage* message)
{
	switch (message->what) {
		default:
			BHandler::MessageReceived(message);
			break;
	}
}
