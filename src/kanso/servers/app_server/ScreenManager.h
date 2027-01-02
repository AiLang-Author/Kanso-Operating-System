/*
 * Copyright 2005, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef SCREEN_MANAGER_H
#define SCREEN_MANAGER_H


#include <AutoDeleter.h>
#include <Looper.h>
#include <ObjectList.h>


class BMessage;

class DrawingEngine;
class HWInterface;
class HWInterfaceListener;
class Screen;


typedef BObjectList<Screen> ScreenList;


class ScreenOwner {
	public:
		virtual ~ScreenOwner() {};
		virtual void	ScreenRemoved(Screen* screen) = 0;
		virtual void	ScreenAdded(Screen* screen) = 0;
		virtual void	ScreenChanged(Screen* screen) = 0;
		// Ask AttachedScreens() which ones there are now.
		virtual void	MonitorsChanged() {}

		virtual bool	ReleaseScreen(Screen* screen) = 0;
};


class ScreenManager : public BLooper {
	public:
		ScreenManager();
		virtual ~ScreenManager();

		Screen*			ScreenAt(int32 index) const;
		int32			CountScreens() const;

		status_t		AcquireScreens(ScreenOwner* owner, int32* wishList,
							int32 wishCount, const char* target, bool force,
							ScreenList& list);
		void			ReleaseScreens(ScreenList& list);

		void			ScreenChanged(Screen* screen);

		// Looks for monitors that came or went, soon and in another thread.
		void			CheckMonitors();
		// The first one is always there. Screens are never deleted, so one
		// whose monitor is gone stays valid.
		void			AttachedScreens(ScreenOwner* owner,
							ScreenList& list);

		virtual void	MessageReceived(BMessage* message);

	private:
		struct screen_item {
			ObjectDeleter<Screen>	screen;
			ScreenOwner*			owner;
			bool					attached;
			ObjectDeleter<HWInterfaceListener>
									listener;
		};

		void			_ScanDrivers();
		screen_item*	_AddHWInterface(HWInterface* interface);
		void			_AddOtherScreens(HWInterface* interface);

		void			_StartWatching();
		static int32	_WatchEntry(void* self);
		void			_Watch();
		void			_Rescan();

		BObjectList<screen_item, true>	fScreenList;
		int				fEvents;
		int				fWake;
};

extern ScreenManager *gScreenManager;

#endif	/* SCREEN_MANAGER_H */
