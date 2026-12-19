/*
 * Copyright 2026, Kanso. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef TEAM_WINDOW_H
#define TEAM_WINDOW_H


#include <OS.h>
#include <Window.h>


class BListView;
class BMenuItem;
class BMessageRunner;
class BStringView;


// Clicking the deskbar replicant opens this window. BMenu clamps a popup to
// the screen bottom, which sits under a bottom deskbar, so the thread rows
// never land on screen. This window is placed in the work area instead.
class TeamWindow : public BWindow {
public:
	static	void				ShowOrActivate();
	// Blocks until the window thread is gone, so Deskbar can unload this
	// add-on without the window still executing in it.
	static	void				Close();

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

private:
								TeamWindow(BRect frame);
	virtual						~TeamWindow();

			void				_Refresh();
			void				_RefreshTeams();
			void				_RefreshThreads(bool allowLocal);
			void				_UpdateStatus();
			void				_UpdateCpuMarks();
			void				_UpdateThreadHeading();
			int32				_SelectedId(BListView* list) const;
			void				_Empty(BListView* list);
			void				_PostView(uint32 what, const char* field,
									int32 value);
			bool				_IdsMatch(BListView* list, const int32* ids,
									int32 count) const;

	static	TeamWindow*			sWindow;

			void				_Reselect(int32 id);

			BListView*			fTeams;
			BListView*			fThreads;
			BStringView*		fTeamHeading;
			BStringView*		fThreadHeading;
			BStringView*		fMemoryLabel;
			BMenuItem*			fPowerItem;
			BMenuItem*			fLiveItem;
			BMenuItem**			fCpuItems;
			BMessageRunner*		fRunner;
			int32				fLocalTeam;
			int32				fThreadsTeam;
			bool				fUpdating;
			bigtime_t			fLastWall;
			bigtime_t			fWall;
			int32				fTeamCpuId[512];
			bigtime_t			fTeamCpuTime[512];
			int32				fTeamCpuCount;
			int32				fThreadCpuId[1024];
			bigtime_t			fThreadCpuTime[1024];
			int32				fThreadCpuCount;
};


#endif // TEAM_WINDOW_H
