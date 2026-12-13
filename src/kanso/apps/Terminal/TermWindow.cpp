#include "TermWindow.h"

#include "TermApp.h"
#include "TermMessages.h"
#include "TermView.h"

#include <Button.h>
#include <Menu.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <ScrollBar.h>
#include <TabView.h>
#include <TextControl.h>


class TermWindow::Page : public BView {
public:
	Page(TermView* term, BScrollBar* bar)
		:
		BView(BRect(0, 0, 100, 100), "page", B_FOLLOW_ALL,
			B_WILL_DRAW | B_FRAME_EVENTS),
		fTerm(term),
		fBar(bar)
	{
		SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
		AddChild(bar);
		AddChild(term);
	}

	// The tab view attaches a page when its tab is selected and leaves its
	// frame alone, so the page fills the container itself.
	void AttachedToWindow()
	{
		BView::AttachedToWindow();
		if (Parent() != NULL) {
			BRect bounds = Parent()->Bounds();
			MoveTo(0, 0);
			ResizeTo(bounds.Width(), bounds.Height());
		}
		_Layout();
	}

	void FrameResized(float, float)
	{
		_Layout();
	}

	TermView* Term() const
	{
		return fTerm;
	}

private:
	void _Layout()
	{
		float width = Bounds().Width();
		float height = Bounds().Height();
		fBar->MoveTo(width - B_V_SCROLL_BAR_WIDTH, 0);
		fBar->ResizeTo(B_V_SCROLL_BAR_WIDTH, height + 1);
		fTerm->MoveTo(0, 0);
		fTerm->ResizeTo(width - B_V_SCROLL_BAR_WIDTH, height);
	}

	TermView* fTerm;
	BScrollBar* fBar;
};


TermWindow::TermWindow()
	:
	BWindow(BRect(80, 60, 980, 680), "Terminal", B_TITLED_WINDOW, 0),
	fMenu(NULL),
	fTabs(NULL),
	fFindBar(NULL),
	fFindQuery(NULL),
	fFindVisible(false)
{
	_BuildMenu();
	fTabs = new BTabView(BRect(0, 0, 100, 100), "tabs");
	AddChild(fTabs);

	fFindBar = new BView(BRect(0, 0, 100, 28), "find", B_FOLLOW_NONE, B_WILL_DRAW);
	fFindBar->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	fFindQuery = new BTextControl(BRect(8, 2, 360, 24), "query", "Find:", "",
		new BMessage(kMsgFindNext));
	fFindQuery->SetModificationMessage(new BMessage(kMsgFindEdit));
	fFindBar->AddChild(fFindQuery);
	fFindBar->AddChild(new BButton(BRect(368, 2, 440, 24), "next", "Next",
		new BMessage(kMsgFindNext)));
	fFindBar->AddChild(new BButton(BRect(448, 2, 530, 24), "prev", "Previous",
		new BMessage(kMsgFindPrev)));
	AddChild(fFindBar);
	fFindBar->Hide();

	_Layout();
	NewTab();
}


TermWindow::~TermWindow()
{
}


bool
TermWindow::QuitRequested()
{
	if (be_app->CountWindows() <= 1)
		be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}


void
TermWindow::_BuildMenu()
{
	fMenu = new BMenuBar(BRect(0, 0, 100, 20), "menu");
	AddChild(fMenu);

	BMenu* file = new BMenu("File");
	BMenuItem* newTab = new BMenuItem("New tab", new BMessage(kMsgNewTab));
	newTab->SetShortcut('T', B_CONTROL_KEY | B_SHIFT_KEY);
	file->AddItem(newTab);
	BMenuItem* newWindow = new BMenuItem("New window", new BMessage(kMsgNewWindow));
	newWindow->SetShortcut('N', B_CONTROL_KEY | B_SHIFT_KEY);
	file->AddItem(newWindow);
	BMenuItem* closeTab = new BMenuItem("Close tab", new BMessage(kMsgCloseTab));
	closeTab->SetShortcut('W', B_CONTROL_KEY | B_SHIFT_KEY);
	file->AddItem(closeTab);
	file->AddSeparatorItem();
	file->AddItem(new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED), 'Q',
		B_CONTROL_KEY | B_SHIFT_KEY));
	fMenu->AddItem(file);

	BMenu* edit = new BMenu("Edit");
	edit->AddItem(new BMenuItem("Copy", new BMessage(kMsgCopy), 'C',
		B_CONTROL_KEY | B_SHIFT_KEY));
	edit->AddItem(new BMenuItem("Paste", new BMessage(kMsgPaste), 'V',
		B_CONTROL_KEY | B_SHIFT_KEY));
	edit->AddItem(new BMenuItem("Select all", new BMessage(kMsgSelectAll), 'A',
		B_CONTROL_KEY | B_SHIFT_KEY));
	edit->AddSeparatorItem();
	edit->AddItem(new BMenuItem("Find", new BMessage(kMsgFind), 'F',
		B_CONTROL_KEY | B_SHIFT_KEY));
	edit->AddSeparatorItem();
	edit->AddItem(new BMenuItem("Clear scrollback", new BMessage(kMsgClear)));
	fMenu->AddItem(edit);

	BMenu* view = new BMenu("View");
	view->AddItem(new BMenuItem("Zoom in", new BMessage(kMsgZoomIn), '+',
		B_CONTROL_KEY));
	view->AddItem(new BMenuItem("Zoom out", new BMessage(kMsgZoomOut), '-',
		B_CONTROL_KEY));
	view->AddItem(new BMenuItem("Reset size", new BMessage(kMsgZoomReset), '0',
		B_CONTROL_KEY));
	fMenu->AddItem(view);
}


void
TermWindow::_Layout()
{
	float menuHeight = fMenu->Frame().Height() + 1;
	float findHeight = fFindVisible ? 30 : 0;
	float width = Bounds().Width();
	float height = Bounds().Height();
	fTabs->MoveTo(0, menuHeight);
	fTabs->ResizeTo(width + 1, height - menuHeight - findHeight + 1);
	fFindBar->MoveTo(0, height - findHeight);
	fFindBar->ResizeTo(width + 1, findHeight);
}


void
TermWindow::FrameResized(float, float)
{
	_Layout();
}


void
TermWindow::NewTab()
{
	TermView* term = new TermView();
	BScrollBar* bar = new BScrollBar(BRect(0, 0, B_V_SCROLL_BAR_WIDTH, 10),
		"scroll", NULL, 0, 0, B_VERTICAL);
	term->SetScrollBar(bar);
	Page* page = new Page(term, bar);
	BTab* tab = new BTab(page);
	fTabs->AddTab(page, tab);
	tab->SetLabel("Terminal");
	fTabs->Select(fTabs->CountTabs() - 1);
	term->MakeFocus(true);
}


void
TermWindow::_CloseTab(int32 index)
{
	if (index < 0 || index >= fTabs->CountTabs())
		return;
	BTab* removed = fTabs->RemoveTab(index);
	if (removed != NULL) {
		BView* view = removed->View();
		removed->SetView(NULL);
		delete view;
		delete removed;
	}
	if (fTabs->CountTabs() == 0) {
		PostMessage(B_QUIT_REQUESTED);
		return;
	}
	TermView* term = _ActiveTerm();
	if (term != NULL)
		term->MakeFocus(true);
}


TermView*
TermWindow::_Term(int32 index) const
{
	BTab* tab = fTabs->TabAt(index);
	if (tab == NULL)
		return NULL;
	Page* page = dynamic_cast<Page*>(tab->View());
	if (page == NULL)
		return NULL;
	return page->Term();
}


TermView*
TermWindow::_ActiveTerm() const
{
	return _Term(fTabs->Selection());
}


int32
TermWindow::_IndexOf(TermView* view) const
{
	for (int32 i = 0; i < fTabs->CountTabs(); i++) {
		if (_Term(i) == view)
			return i;
	}
	return -1;
}


bool
TermWindow::_Knows(TermView* view) const
{
	return _IndexOf(view) >= 0;
}


void
TermWindow::_SetFindVisible(bool visible)
{
	if (visible == fFindVisible)
		return;
	fFindVisible = visible;
	if (visible)
		fFindBar->Show();
	else
		fFindBar->Hide();
	_Layout();
	if (visible)
		fFindQuery->MakeFocus(true);
	else if (_ActiveTerm() != NULL)
		_ActiveTerm()->MakeFocus(true);
}


void
TermWindow::_Find(bool forward, bool fromEdit)
{
	TermView* term = _ActiveTerm();
	if (term == NULL || fFindQuery->Text() == NULL)
		return;
	if (fromEdit && fFindQuery->Text()[0] == '\0')
		return;
	term->Find(fFindQuery->Text(), forward);
}


void
TermWindow::MessageReceived(BMessage* message)
{
	void* pointer = NULL;
	TermView* from = NULL;
	if (message->FindPointer("view", &pointer) == B_OK)
		from = static_cast<TermView*>(pointer);

	switch (message->what) {
		case kMsgPtyData:
		{
			if (!_Knows(from))
				break;
			const void* data = NULL;
			ssize_t size = 0;
			if (message->FindData("data", B_RAW_TYPE, &data, &size) == B_OK)
				from->PushBytes(data, (size_t)size);
			break;
		}
		case kMsgPtyExit:
			if (_Knows(from)) {
				from->ShellExited();
				int32 index = _IndexOf(from);
				BTab* tab = fTabs->TabAt(index);
				if (tab != NULL)
					tab->SetLabel("Finished");
			}
			break;
		case kMsgTitle:
		{
			if (!_Knows(from))
				break;
			const char* title = NULL;
			if (message->FindString("title", &title) == B_OK && title != NULL
				&& title[0] != '\0') {
				BTab* tab = fTabs->TabAt(_IndexOf(from));
				if (tab != NULL)
					tab->SetLabel(title);
				if (from == _ActiveTerm())
					SetTitle(title);
			}
			break;
		}
		case kMsgNewTab:
			NewTab();
			break;
		case kMsgCloseTab:
			_CloseTab(fTabs->Selection());
			break;
		case kMsgNewWindow:
			be_app->PostMessage(kMsgNewWindow);
			break;
		case kMsgCopy:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->Copy();
			break;
		case kMsgPaste:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->Paste();
			break;
		case kMsgSelectAll:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->SelectAll();
			break;
		case kMsgClear:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->Clear();
			break;
		case kMsgFind:
			_SetFindVisible(!fFindVisible);
			break;
		case kMsgFindEdit:
		case kMsgFindNext:
			_Find(true, message->what == kMsgFindEdit);
			break;
		case kMsgFindPrev:
			_Find(false, false);
			break;
		case kMsgZoomIn:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->Zoom(1);
			break;
		case kMsgZoomOut:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->Zoom(-1);
			break;
		case kMsgZoomReset:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->Zoom(0);
			break;
		default:
			BWindow::MessageReceived(message);
			break;
	}
}
