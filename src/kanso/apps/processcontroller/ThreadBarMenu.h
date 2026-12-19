/*
 * Copyright 2000, Georges-Edouard Berenger. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _THREAD_BAR_MENU_H_
#define _THREAD_BAR_MENU_H_


#include <Menu.h>
#include <OS.h>


typedef struct {
	thread_id	thread;
	int			last_round;
} ThreadRec;

class ThreadBarMenu : public BMenu {
	public:
						ThreadBarMenu(const char *title, team_id team, int32 threadCount);
		virtual			~ThreadBarMenu();
		virtual	void	AttachedToWindow();
		virtual	BPoint	ScreenLocation();
		virtual void	Draw(BRect updateRect);
		void			AddNew();
		void			Update();
		void			Init();
		void			Reset(team_id team);

	private:
		bool			IsApplicationThread(const thread_info& info) const;
		void			AdoptThread(const thread_info& info);
		ThreadBarMenu*	SystemMenu();

		ThreadRec*		fThreadsRec;
		int				fThreadsRecCount;
		team_id			fTeam;
		int				fRound;
		// The team submenu fills itself when shown. The "System threads"
		// child is filled by its parent and must not walk the team again.
		bool			fLazy;
		bool			fSystemOnly;
		ThreadBarMenu*	fSystemMenu;
		char			fTeamName[B_OS_NAME_LENGTH];
};

#endif // _THREAD_BAR_MENU_H_
