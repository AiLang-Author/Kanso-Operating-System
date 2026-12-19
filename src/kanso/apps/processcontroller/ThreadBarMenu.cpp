/*
 * Copyright 2000, Georges-Edouard Berenger. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

#include "ThreadBarMenu.h"

#include "PriorityMenu.h"
#include "ProcessController.h"
#include "ThreadBarMenuItem.h"
#include "Utilities.h"

#include <Catalog.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ProcessController"

#define EXTRA 20


ThreadBarMenu::ThreadBarMenu(const char *title, team_id team, int32 threadCount)
	: BMenu(title),
	fThreadsRecCount(threadCount + EXTRA),
	fTeam(team),
	fLazy(true),
	fSystemOnly(false),
	fSystemMenu(NULL)
{
	fTeamName[0] = '\0';
	SetFont(be_plain_font);
	fThreadsRec = (ThreadRec*) malloc(sizeof(ThreadRec) * fThreadsRecCount);
	Init();
	fRound = 0;	// for syslog
}


ThreadBarMenu::~ThreadBarMenu()
{
	free(fThreadsRec);
	if (gCurrentThreadBarMenu == this)
		gCurrentThreadBarMenu = NULL;
}


void
ThreadBarMenu::Init()
{
	int k = 0;
	while (k < fThreadsRecCount)
		fThreadsRec[k++].thread = -1;
	fRound = 1;
	fSystemMenu = NULL;
}


void
ThreadBarMenu::Reset(team_id team)
{
	fTeam = team;
	fTeamName[0] = '\0';
	// RemoveItems deletes the system submenu. Drop the pointer first.
	fSystemMenu = NULL;
	RemoveItems(0, CountItems(), true);
	Init();
}


void
ThreadBarMenu::AttachedToWindow()
{
	BMenu::AttachedToWindow();
	// Threads are enumerated when this menu is shown, not when the deskbar
	// popup is built. The system-thread child is already filled by its parent.
	if (fLazy)
		AddNew();
}


BPoint
ThreadBarMenu::ScreenLocation()
{
	BPoint where = BMenu::ScreenLocation();
	return pin_menu_on_screen(where, Bounds().Width(), Bounds().Height(),
		Window(), false);
}


void
ThreadBarMenu::Draw(BRect r)
{
	gCurrentThreadBarMenu = this;
	BMenu::Draw(r);
}


bool
ThreadBarMenu::IsApplicationThread(const thread_info& info) const
{
	// The main thread's id is the team id. Named workers (windows, sockets)
	// differ from the process comm. Port listeners keep that comm and are
	// the threads a user does not want in the kill list.
	if (info.thread == fTeam)
		return true;
	if (fTeamName[0] == '\0')
		return true;
	return strcmp(info.name, fTeamName) != 0;
}


void
ThreadBarMenu::AdoptThread(const thread_info& info)
{
	int32 k = 0;
	while (k < fThreadsRecCount && fThreadsRec[k].thread != info.thread)
		k++;
	if (k < fThreadsRecCount) {
		fThreadsRec[k].last_round = fRound;
		return;
	}

	k = 0;
	while (k < fThreadsRecCount
		&& !(fThreadsRec[k].thread == -1
			|| fThreadsRec[k].last_round + 1 < fRound))
		k++;
	if (k == fThreadsRecCount) {
		int32 lastk = fThreadsRecCount;
		fThreadsRecCount += EXTRA;
		fThreadsRec = (ThreadRec*) realloc(fThreadsRec,
			sizeof(ThreadRec) * fThreadsRecCount);
		while (lastk < fThreadsRecCount)
			fThreadsRec[lastk++].thread = -1;
	}
	fThreadsRec[k].thread = info.thread;
	fThreadsRec[k].last_round = fRound;

	BMessage* killThread = new BMessage('KlTh');
	killThread->AddInt32("thread", info.thread);
	PriorityMenu* prio = new PriorityMenu(info.thread, info.priority);
	prio->SetFont(be_plain_font);
	ThreadBarMenuItem* item = new ThreadBarMenuItem(info.name, info.thread,
		prio, killThread);
	item->SetTarget(gPCView);
	AddItem(item);
}


ThreadBarMenu*
ThreadBarMenu::SystemMenu()
{
	if (fSystemMenu != NULL)
		return fSystemMenu;

	fSystemMenu = new ThreadBarMenu(B_TRANSLATE("System threads"), fTeam, EXTRA);
	fSystemMenu->fLazy = false;
	fSystemMenu->fSystemOnly = true;
	snprintf(fSystemMenu->fTeamName, sizeof(fSystemMenu->fTeamName), "%s",
		fTeamName);
	fSystemMenu->SetFont(be_plain_font);
	AddItem(fSystemMenu);
	return fSystemMenu;
}


void
ThreadBarMenu::AddNew()
{
	if (fTeamName[0] == '\0') {
		team_info teamInfo;
		if (get_team_info(fTeam, &teamInfo) == B_OK) {
			snprintf(fTeamName, sizeof(fTeamName), "%s", teamInfo.name);
		}
	}

	thread_info info;
	int32 cookie = 0;
	while (get_next_thread_info(fTeam, &cookie, &info) == B_OK) {
		const bool application = IsApplicationThread(info);
		if (fSystemOnly) {
			if (!application)
				AdoptThread(info);
			continue;
		}
		if (application)
			AdoptThread(info);
		else
			SystemMenu()->AdoptThread(info);
	}
	fRound++;
}


void
ThreadBarMenu::Update()
{
	AddNew();
	int32 k = 0;
	while (k < CountItems()) {
		// The system-thread submenu is not a bar item. A range delete would
		// remove it along with a dead neighbor.
		ThreadBarMenuItem* item = dynamic_cast<ThreadBarMenuItem*>(ItemAt(k));
		if (item == NULL) {
			k++;
			continue;
		}
		item->BarUpdate();
		item->DrawBar(false);
		if (item->fKernel < 0) {
			RemoveItem(k);
			delete item;
		} else
			k++;
	}
}
