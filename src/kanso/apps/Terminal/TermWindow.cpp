#include "TermWindow.h"

#include "TermApp.h"
#include "TermMessages.h"
#include "TermView.h"

#include <Button.h>
#include <Menu.h>
#include <string.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <ScrollBar.h>
#include <TabView.h>
#include <TextControl.h>


// Tells the shell view which line to show. It has no target, because
// BScrollBar would scroll a target by pixels.
class TermScrollBar : public BScrollBar {
public:
	TermScrollBar(TermView* term)
		:
		BScrollBar(BRect(0, 0, B_V_SCROLL_BAR_WIDTH, 10), "scroll", NULL, 0, 0,
			B_VERTICAL),
		fTerm(term)
	{
	}

	void ValueChanged(float value) override
	{
		BScrollBar::ValueChanged(value);
		fTerm->ScrollBarMoved(Value());
	}

private:
	TermView* fTerm;
};


class TermWindow::Page : public BView {
public:
	Page(TermView* term, BScrollBar* bar)
		:
		BView(BRect(0, 0, 100, 100), "page", B_FOLLOW_ALL,
			B_WILL_DRAW | B_FRAME_EVENTS),
		fTerm(term),
		fBar(bar)
	{
		// Same reason as the tab strip: a title change must not clear this
		// page to the panel colour before the shell is painted again.
		SetViewColor(B_TRANSPARENT_COLOR);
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


// Extra width on the right of every tab. The title keeps the width it had
// before, and the close mark sits in this slot.
static const float kCloseSlot = 16.0f;
static const float kCloseSide = 12.1f;


static BRect
CloseButtonRect(BRect tab)
{
	BRect button;
	float pad = (kCloseSlot - kCloseSide) / 2.0f;
	button.right = tab.right - pad;
	button.left = button.right - kCloseSide;
	float dy = (tab.Height() - kCloseSide) / 2.0f;
	button.top = tab.top + dy;
	button.bottom = button.top + kCloseSide;
	return button;
}


static void
DrawCloseButton(BView* owner, BRect tab)
{
	BRect button = CloseButtonRect(tab);
	owner->PushState();
	owner->SetDrawingMode(B_OP_COPY);
	rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
	rgb_color fill = tint_color(base, base.IsLight() ? B_DARKEN_1_TINT
		: B_LIGHTEN_1_TINT);
	owner->SetHighColor(fill);
	owner->FillRect(button);
	owner->SetHighColor(ui_color(B_PANEL_TEXT_COLOR));
	owner->SetPenSize(1.3f);
	BRect mark = button;
	mark.InsetBy(2.75f, 2.75f);
	owner->StrokeLine(mark.LeftTop(), mark.RightBottom());
	owner->StrokeLine(mark.RightTop(), mark.LeftBottom());
	owner->PopState();
}


class TermTab : public BTab {
public:
	TermTab(BView* contents)
		:
		BTab(contents)
	{
	}

	void DrawLabel(BView* owner, BRect frame) override
	{
		// The close mark occupies the slot. Clip so a long title cannot
		// paint across it.
		frame.right -= kCloseSlot;
		owner->PushState();
		owner->ClipToRect(frame);
		BTab::DrawLabel(owner, frame);
		owner->PopState();
	}

	void DrawTab(BView* owner, BRect frame, tab_position position,
		bool full) override
	{
		BTab::DrawTab(owner, frame, position, full);
		DrawCloseButton(owner, frame);
	}
};


// The view stays transparent so app_server does not clear it before Draw.
// That clear is what the pointer copies while the mouse moves. The tab chrome
// paints only an inset, and it does not paint the band between the tabs and
// the page. That band kept the desktop colour and the bottoms of old titles.
// Fill every pixel this view owns. The page is a child, so the fill stops at
// its frame and the shell is not painted over.
class TermTabs : public BTabView {
public:
	TermTabs(BRect frame, const char* name)
		:
		BTabView(frame, name)
	{
	}

	void Draw(BRect updateRect) override
	{
		PushState();
		SetDrawingMode(B_OP_COPY);
		rgb_color base = ui_color(B_PANEL_BACKGROUND_COLOR);
		base.alpha = 255;
		SetHighColor(base);
		FillRect(Bounds());
		PopState();

		BTabView::Draw(updateRect);
	}

	BRect TabFrame(int32 index) const override
	{
		BRect frame = BTabView::TabFrame(index);
		if (frame.left > frame.right || TabSide() != kTopSide)
			return frame;

		frame.left += index * kCloseSlot;
		frame.right += (index + 1) * kCloseSlot;
		return frame;
	}

	void MouseDown(BPoint where) override
	{
		int32 buttons = 0;
		if (Window() != NULL && Window()->CurrentMessage() != NULL)
			Window()->CurrentMessage()->FindInt32("buttons", &buttons);

		for (int32 i = 0; i < CountTabs(); i++) {
			BRect tab = TabFrame(i);
			if (!tab.Contains(where))
				continue;

			// The mark closes that tab. The middle button closes any tab.
			bool close = (buttons & B_TERTIARY_MOUSE_BUTTON) != 0
				|| where.x >= tab.right - kCloseSlot;
			if (close && Window() != NULL) {
				BMessage message(kMsgCloseTab);
				message.AddInt32("index", i);
				Window()->PostMessage(&message);
				return;
			}
			break;
		}

		BTabView::MouseDown(where);
	}
};


TermWindow::TermWindow()
	:
	BWindow(BRect(80, 60, 980, 680), "Terminal", B_TITLED_WINDOW, 0),
	fMenu(NULL),
	fTabs(NULL),
	fDrain(NULL),
	fFindBar(NULL),
	fFindQuery(NULL),
	fFindVisible(false)
{
	_BuildMenu();
	fTabs = new TermTabs(BRect(0, 0, 100, 100), "tabs");
	// TermTabs::Draw fills the chrome. An opaque view colour would be cleared
	// onto it before that draw, and the pointer copies the clear while it moves.
	fTabs->SetViewColor(B_TRANSPARENT_COLOR);
	if (BView* container = fTabs->ContainerView())
		container->SetViewColor(B_TRANSPARENT_COLOR);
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
	// One painter, this window's thread. It also empties every tab's pty.
	// A reader thread that waits on this thread fills the pty and the shell
	// blocks in write.
	fDrain = new BMessageRunner(BMessenger(this), new BMessage(kMsgDrain), 20000);
}


TermWindow::~TermWindow()
{
	delete fDrain;
	fDrain = NULL;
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
	newTab->SetShortcut('T', B_COMMAND_KEY | B_SHIFT_KEY);
	file->AddItem(newTab);
	BMenuItem* newWindow = new BMenuItem("New window", new BMessage(kMsgNewWindow));
	newWindow->SetShortcut('N', B_COMMAND_KEY | B_SHIFT_KEY);
	file->AddItem(newWindow);
	BMenuItem* closeTab = new BMenuItem("Close tab", new BMessage(kMsgCloseTab));
	closeTab->SetShortcut('W', B_COMMAND_KEY | B_SHIFT_KEY);
	file->AddItem(closeTab);
	file->AddSeparatorItem();
	file->AddItem(new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED), 'Q',
		B_COMMAND_KEY | B_SHIFT_KEY));
	fMenu->AddItem(file);

	BMenu* edit = new BMenu("Edit");
	edit->AddItem(new BMenuItem("Copy", new BMessage(kMsgCopy), 'C',
		B_COMMAND_KEY | B_SHIFT_KEY));
	edit->AddItem(new BMenuItem("Paste", new BMessage(kMsgPaste), 'V',
		B_COMMAND_KEY | B_SHIFT_KEY));
	edit->AddItem(new BMenuItem("Paste image", new BMessage(kMsgPasteImage)));
	edit->AddItem(new BMenuItem("Select all", new BMessage(kMsgSelectAll), 'A',
		B_COMMAND_KEY | B_SHIFT_KEY));
	edit->AddSeparatorItem();
	edit->AddItem(new BMenuItem("Find", new BMessage(kMsgFind), 'F',
		B_COMMAND_KEY | B_SHIFT_KEY));
	edit->AddSeparatorItem();
	edit->AddItem(new BMenuItem("Clear scrollback", new BMessage(kMsgClear)));
	fMenu->AddItem(edit);

	BMenu* view = new BMenu("View");
	view->AddItem(new BMenuItem("Zoom in", new BMessage(kMsgZoomIn), '+',
		B_COMMAND_KEY));
	view->AddItem(new BMenuItem("Zoom out", new BMessage(kMsgZoomOut), '-',
		B_COMMAND_KEY));
	view->AddItem(new BMenuItem("Reset size", new BMessage(kMsgZoomReset), '0',
		B_COMMAND_KEY));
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
	BScrollBar* bar = new TermScrollBar(term);
	term->SetScrollBar(bar);
	Page* page = new Page(term, bar);
	BTab* tab = new TermTab(page);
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
	// ~BTab deletes the page. SetView(NULL) leaves the pointer in place, so
	// deleting the page here and then the tab frees that page twice.
	delete fTabs->RemoveTab(index);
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


/*!	A window keeps every key pressed with the shortcut key for itself. That
	key is Ctrl, and Ctrl+C has to reach the shell.
*/
void
TermWindow::DispatchMessage(BMessage* message, BHandler* target)
{
	if (message->what == B_KEY_DOWN || message->what == B_UNMAPPED_KEY_DOWN) {
		TermView* term = dynamic_cast<TermView*>(target);
		if (term != NULL && term == CurrentFocus()
			&& (!message->HasInt32("_token")
				|| message->GetBool("_feed_focus", false))
			&& term->TakesKey(message)) {
			const char* bytes = message->GetString("bytes", "");
			// Ctrl+Space is a zero byte.
			int32 length = (int32)strlen(bytes);
			term->KeyDown(bytes, length > 0 ? length : 1);
			return;
		}
	}
	BWindow::DispatchMessage(message, target);
}


void
TermWindow::MessageReceived(BMessage* message)
{
	void* pointer = NULL;
	TermView* from = NULL;
	if (message->FindPointer("view", &pointer) == B_OK)
		from = static_cast<TermView*>(pointer);

	switch (message->what) {
		case kMsgDrain:
		{
			// A tab whose shell exited closes; the last one closes the window.
			for (int32 i = fTabs->CountTabs() - 1; i >= 0; i--) {
				TermView* term = _Term(i);
				if (term != NULL && term->Drain())
					_CloseTab(i);
			}
			break;
		}
		case kMsgTitle:
		{
			if (!_Knows(from))
				break;
			const char* title = NULL;
			if (message->FindString("title", &title) == B_OK && title != NULL
				&& title[0] != '\0') {
				BTab* tab = fTabs->TabAt(_IndexOf(from));
				if (tab != NULL && (tab->Label() == NULL
					|| strcmp(tab->Label(), title) != 0))
					tab->SetLabel(title);
				if (from == _ActiveTerm() && strcmp(Title(), title) != 0)
					SetTitle(title);
			}
			break;
		}
		case kMsgNewTab:
			NewTab();
			break;
		case kMsgCloseTab:
		{
			int32 index = fTabs->Selection();
			message->FindInt32("index", &index);
			_CloseTab(index);
			break;
		}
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
		case kMsgPasteImage:
			if (_ActiveTerm() != NULL)
				_ActiveTerm()->PasteImage();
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
