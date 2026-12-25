/*
 * Copyright 2004-2008, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Jérôme Duval
 *		Axel Doerfler, axeld@pinc-software.de
 */
#ifndef TEAM_MONITOR_WINDOW_H
#define TEAM_MONITOR_WINDOW_H


#include <HashMap.h>
#include <List.h>
#include <OS.h>
#include <Window.h>

#include "TeamListItem.h"


class BButton;
class BMessageRunner;
class BOutlineListView;
class BStringView;
class TeamDescriptionView;

class TeamMonitorWindow : public BWindow {
public:
							TeamMonitorWindow();
	virtual					~TeamMonitorWindow();

	virtual	void			MessageReceived(BMessage* message);
	virtual	void			Show();
	virtual	bool			QuitRequested();

			void			NoteQuit(const char* which);
			void			NoteLaunch(const char* which);
			void			AllowQuit();
			bool			HandleKeyDown(BMessage* message);

private:
			void			_ShowNow();
			void			_HideNow();
			void			_UpdateList();
			void			_SetNotice(const char* text);
			void			_NoteQuit(const char* which);
			void			_NoteLaunch(const char* which);
			void			_ScheduleCrash();
			void			_CheckCrash();
			void			_RefreshNotice();
			void			_RestartDesktop();
			void			_ShutDown(bool reboot);
			void			_QuitTeam(TeamListItem* item);
			void			_MarkUnquittable(BMessage* message);

			bool			fQuitting;
			bool			fAnnouncedDeskbar;
			bool			fAnnouncedTracker;
			bigtime_t		fDeskbarQuitAt;
			bigtime_t		fTrackerQuitAt;
			BMessageRunner*	fUpdateRunner;
			BMessageRunner*	fCrashRunner;
			BOutlineListView*	fListView;
			BButton*		fCancelButton;
			BButton*		fKillButton;
			BButton*		fQuitButton;
			BButton*		fRestartDesktopButton;
			BStringView*	fNotice;
			TeamDescriptionView*	fDescriptionView;
			BList			fTeamQuitterList;
			HashMap<HashKey32<int32>, TeamListItem*>	fItemMap;
};

extern TeamMonitorWindow* gTeamMonitorWindow;

// Posted to input_server. A second press while the window is open
// brings the same window forward.
static const uint32 kMsgCtrlAltDelPressed = 'TMcp';
static const uint32 kMsgPowerButtonPressed = 'TMpb';

void TeamMonitorNoteRoster(uint32 what, const char* signature);


#endif	// TEAM_MONITOR_WINDOW_H
