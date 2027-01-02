/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_SETTINGS_LIST_PANE_H
#define KANSO_SETTINGS_LIST_PANE_H


#include <vector>

#include <GroupView.h>
#include <ListView.h>
#include <String.h>


class BButton;
class SettingsWindow;


// One line of a list: a name, and under it what there is to know about it.
// A wireless network also has signal bars and a padlock.
struct Entry {
	BString		key;
	BString		title;
	BString		detail;
	int			bars = -1;		// 0 to 4, or -1 for no bars
	bool		secure = false;	// padlock closed or open, with bars only

	bool operator==(const Entry& other) const
	{
		return key == other.key && title == other.title
			&& detail == other.detail && bars == other.bars
			&& secure == other.secure;
	}
};


// A view the window tells when its tab was read again.
class LiveView {
public:
	virtual						~LiveView() {}
	virtual	void				Refresh() = 0;
};


// A list with buttons beside it. The subclass fills it from what its page
// read and acts on the buttons, which arrive as messages.
class ListPane : public BGroupView, public LiveView {
public:
								ListPane(SettingsWindow* window);

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

protected:
			BButton*			AddButton(const char* label, uint32 what);
			// A control of its own line under the list.
			void				AddBelow(BView* view);
			void				SetEntries(const std::vector<Entry>& entries,
									const char* whenEmpty);
			const Entry*		Selected() const;
	virtual	void				SelectionChanged() = 0;

			SettingsWindow*		fWindow;

private:
			BListView*			fList;
			BGroupView*			fListColumn;
			BGroupView*			fButtonColumn;
			std::vector<BButton*>	fButtons;
			std::vector<Entry>	fEntries;
			bool				fFilled;
};


#endif	// KANSO_SETTINGS_LIST_PANE_H
