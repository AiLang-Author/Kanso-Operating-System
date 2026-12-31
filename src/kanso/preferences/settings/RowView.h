/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_SETTINGS_ROW_VIEW_H
#define KANSO_SETTINGS_ROW_VIEW_H


#include <GroupView.h>

#include "Setting.h"


class BControl;
class BMenuField;
class BStringView;


// One setting on the screen: its name, its control, and at the end why it
// can't be used, if that is so.
class RowView : public BGroupView {
public:
								RowView(const SettingRef& setting,
									SettingsWindow* window, float labelWidth);

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

			// Shows the value the setting has now. Text somebody is typing
			// is left alone unless `force` is set.
			void				Update(bool force);

private:
			void				_BuildMenu();

			SettingRef			fSetting;
			SettingsWindow*		fWindow;
			BControl*			fControl;
			BMenuField*			fMenuField;
			BStringView*		fNote;
			BString				fMenuState;
};


BString why_blocked(const Setting& setting, bool admin);


#endif	// KANSO_SETTINGS_ROW_VIEW_H
