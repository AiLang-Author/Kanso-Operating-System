/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_ABOUT_OVERVIEW_VIEW_H
#define KANSO_ABOUT_OVERVIEW_VIEW_H


#include <View.h>


class BStringView;
class MeterView;


// What this PC is, and how busy it is right now.
class OverviewView : public BView {
public:
								OverviewView();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				Pulse();

private:
			void				_ReadCpu();
			void				_ReadMemory();
			void				_ReadDisk();
			void				_ReadUptime();

			BStringView*		fUptime;
			MeterView*			fCpu;
			MeterView*			fMemory;
			MeterView*			fDisk;
			uint64				fBusyTicks;
			uint64				fAllTicks;
			bigtime_t			fNextDisk;
};


#endif	// KANSO_ABOUT_OVERVIEW_VIEW_H
