#ifndef TERM_WINDOW_H
#define TERM_WINDOW_H

#include <Window.h>

class BMenuBar;
class BMessageRunner;
class BScrollBar;
class BTabView;
class BTextControl;
class BView;
class TermView;


class TermWindow : public BWindow {
public:
								TermWindow();
	virtual						~TermWindow();

	virtual	bool				QuitRequested();
	virtual	void				DispatchMessage(BMessage* message,
									BHandler* target);
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				FrameResized(float newWidth, float newHeight);

			void				NewTab();

private:
			class Page;

			void				_BuildMenu();
			void				_Layout();
			void				_CloseTab(int32 index);
			TermView*			_ActiveTerm() const;
			TermView*			_Term(int32 index) const;
			int32				_IndexOf(TermView* view) const;
			bool				_Knows(TermView* view) const;
			void				_SetFindVisible(bool visible);
			void				_Find(bool forward, bool fromEdit);

private:
			BMenuBar*			fMenu;
			BTabView*			fTabs;
			BMessageRunner*		fDrain;
			BView*				fFindBar;
			BTextControl*		fFindQuery;
			bool				fFindVisible;
};

#endif
