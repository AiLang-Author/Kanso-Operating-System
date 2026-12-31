/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_SETTINGS_WINDOW_H
#define KANSO_SETTINGS_WINDOW_H


#include <vector>

#include <Window.h>

#include "Setting.h"
#include "Worker.h"


class BButton;
class BCardLayout;
class BCheckBox;
class BGroupView;
class BListView;
class BMessageRunner;
class BStringView;
class BTabView;
class BTextControl;
class LiveView;
class RowView;


static const uint32 kMsgOpenTab = 'opTb';
	// "tab": the id of a page and a tab, like "devices/all"


class SettingsWindow : public BWindow {
public:
								SettingsWindow();
	virtual						~SettingsWindow();

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

			bool				IsAdmin() const { return fPerson.admin; }

			// For the rows and the pages, with the window locked.
			void				Change(const SettingRef& setting,
									const BString& value);
			void				Press(const SettingRef& setting);
			void				SetStatus(const char* text);
			// Runs a job that may take long, then reads the tab again.
			void				RunAside(const Worker::Job& job);
			void				Reload();
			void				OpenTab(const char* id);

private:
			void				_SelectPage(int32 page, int32 tab);
			void				_FillTabs(int32 wantedTab);
			void				_ShowTab();
			void				_FillRows();
			void				_Refresh(bool force);
			BString				_RowState() const;
			void				_Load();
			void				_Finished(const SettingRef& setting,
									status_t status);
			std::vector<SettingRef>	_Changes() const;
			void				_FillReview();
			void				_Revert(const SettingRef& setting);
			void				_Search();
			void				_OpenHit(int32 index);
			void				_SetAdvanced(bool advanced);
			Tab*				_CurrentTab();
			void				_LoadWindow();
			void				_SaveWindow();

private:
			struct Hit {
				int32			page;
				int32			tab;
				bool			advanced;
			};

			Person				fPerson;
			std::vector<Page>	fPages;
			int32				fPage;
			int32				fTab;
			std::vector<int32>	fShownTabs;
			bool				fAdvanced;
			bool				fReviewing;
			bool				fFillingTabs;

			Worker*				fLoader;
			Worker*				fActions;
			int32				fLoadSerial;
			bool				fLoading;
			bigtime_t			fLastLoad;
			BMessageRunner*		fPulse;

			BListView*			fPageList;
			BTextControl*		fSearch;
			BCardLayout*		fCards;
			BTabView*			fTabs;
			BListView*			fHitList;
			std::vector<Hit>	fHits;
			BGroupView*			fReview;
			BCheckBox*			fAdvancedBox;
			BStringView*		fStatus;
			BButton*			fRevert;

			std::vector<RowView*>	fRows;
			std::vector<LiveView*>	fLive;
			BString				fRowState;
			std::vector<SettingRef>	fReviewed;
};


#endif	// KANSO_SETTINGS_WINDOW_H
