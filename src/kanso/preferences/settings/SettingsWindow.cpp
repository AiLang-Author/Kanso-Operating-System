/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "SettingsWindow.h"

#include <algorithm>
#include <string.h>

#include <Application.h>
#include <Box.h>
#include <Button.h>
#include <CardLayout.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <ControlLook.h>
#include <File.h>
#include <FindDirectory.h>
#include <GroupLayout.h>
#include <GroupView.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MessageRunner.h>
#include <Path.h>
#include <Screen.h>
#include <ScrollView.h>
#include <SeparatorView.h>
#include <SpaceLayoutItem.h>
#include <StringFormat.h>
#include <StringView.h>
#include <TabView.h>
#include <TextControl.h>

#include "Accounts.h"
#include "AccountDialogs.h"
#include "ListPane.h"
#include "RowView.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SettingsWindow"


static const uint32 kMsgPage = 'page';
static const uint32 kMsgTab = 'tabS';
static const uint32 kMsgSearch = 'srch';
static const uint32 kMsgHit = 'hitS';
static const uint32 kMsgAdvanced = 'advS';
static const uint32 kMsgReview = 'revw';
static const uint32 kMsgRevertOne = 'rev1';
static const uint32 kMsgRevertAll = 'revA';
static const uint32 kMsgKeep = 'keep';
static const uint32 kMsgWake = 'wake';
static const uint32 kMsgRefresh = 'refS';
static const uint32 kMsgPulse = 'plsS';

static const char* const kWindowFile = "Settings window";


// Tells the window when another tab is chosen, by mouse or keyboard.
class PageTabs : public BTabView {
public:
	PageTabs()
		:
		BTabView("tabs", B_WIDTH_FROM_LABEL)
	{
	}

	virtual void Select(int32 index)
	{
		BTabView::Select(index);
		if (Window() != NULL) {
			BMessage message(kMsgTab);
			message.AddInt32("index", index);
			Window()->PostMessage(&message);
		}
	}
};


class PageItem : public BStringItem {
public:
	PageItem(const char* text)
		:
		BStringItem(text)
	{
	}

	virtual void Update(BView* owner, const BFont* font)
	{
		BStringItem::Update(owner, font);
		SetHeight(ceilf(font->Size() * 2.4f));
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete)
	{
		rgb_color low = owner->LowColor();
		rgb_color high = owner->HighColor();
		if (IsSelected() || complete) {
			owner->SetLowColor(IsSelected()
				? ui_color(B_LIST_SELECTED_BACKGROUND_COLOR)
				: owner->ViewColor());
			owner->FillRect(frame, B_SOLID_LOW);
		}
		owner->SetHighColor(ui_color(IsSelected()
			? B_LIST_SELECTED_ITEM_TEXT_COLOR : B_LIST_ITEM_TEXT_COLOR));
		font_height height;
		owner->GetFontHeight(&height);
		float baseline = frame.top + (frame.Height() + height.ascent
			- height.descent) / 2;
		owner->DrawString(Text(), BPoint(frame.left
			+ be_control_look->DefaultLabelSpacing() * 1.5f, baseline));
		owner->SetLowColor(low);
		owner->SetHighColor(high);
	}
};


SettingsWindow::SettingsWindow()
	:
	BWindow(BRect(0, 0, 859, 559), B_TRANSLATE_SYSTEM_NAME("Settings"),
		B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS),
	fPage(-1),
	fTab(0),
	fAdvanced(false),
	fReviewing(false),
	fFillingTabs(false),
	fLoadSerial(0),
	fLoading(false),
	fLastLoad(0),
	fPulse(NULL)
{
	AccountStatus account = Accounts::Status();
	fPerson.name = account.name.c_str();
	fPerson.admin = account.ok && account.admin;

	fPages.push_back(make_personalization_page());
	fPages.push_back(make_display_page());
	fPages.push_back(make_devices_page());
	fPages.push_back(make_sound_page());
	fPages.push_back(make_network_page());
	fPages.push_back(make_power_page());
	fPages.push_back(make_users_page(fPerson));
	fPages.push_back(make_time_page());
	fPages.push_back(make_update_page(fPerson));

	fSearch = new BTextControl("search", B_TRANSLATE("Search:"), "", NULL);
	fSearch->SetModificationMessage(new BMessage(kMsgSearch));

	fPageList = new BListView("pages");
	float width = 0;
	for (const Page& page : fPages) {
		fPageList->AddItem(new PageItem(page.name));
		width = std::max(width, be_plain_font->StringWidth(page.name));
	}
	width += be_control_look->DefaultLabelSpacing() * 6;
	fPageList->SetExplicitMinSize(BSize(width, B_SIZE_UNSET));
	fPageList->SetSelectionMessage(new BMessage(kMsgPage));
	BScrollView* pageScroll = new BScrollView("page scroll", fPageList, 0,
		false, false, B_FANCY_BORDER);
	pageScroll->SetExplicitMaxSize(BSize(width, B_SIZE_UNLIMITED));

	fTabs = new PageTabs();
	fTabs->SetBorder(B_FANCY_BORDER);

	fHitList = new BListView("results");
	fHitList->SetInvocationMessage(new BMessage(kMsgHit));
	fHitList->SetSelectionMessage(new BMessage(kMsgHit));
	BScrollView* hitScroll = new BScrollView("result scroll", fHitList, 0,
		false, true, B_FANCY_BORDER);

	BView* cards = new BView("cards", 0);
	fCards = new BCardLayout();
	cards->SetLayout(fCards);
	fCards->AddView(fTabs);
	fCards->AddView(hitScroll);
	fCards->SetVisibleItem((int32)0);

	fReview = new BGroupView(B_VERTICAL, B_USE_SMALL_SPACING);
	fReview->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	fAdvancedBox = new BCheckBox("advanced",
		B_TRANSLATE("Show advanced settings"), new BMessage(kMsgAdvanced));
	fStatus = new BStringView("status", "");
	fStatus->SetTruncation(B_TRUNCATE_END);
	fStatus->SetExplicitMinSize(BSize(0, B_SIZE_UNSET));
	fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fStatus->SetAlignment(B_ALIGN_RIGHT);
	fRevert = new BButton("revert", B_TRANSLATE("Nothing to revert"),
		new BMessage(kMsgReview));
	fRevert->SetEnabled(false);

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_SPACING)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.AddGroup(B_VERTICAL, B_USE_DEFAULT_SPACING, 0)
				.Add(fSearch)
				.Add(pageScroll)
			.End()
			.AddGroup(B_VERTICAL, B_USE_DEFAULT_SPACING, 1)
				.Add(cards, 1)
				.Add(fReview, 0)
			.End()
		.End()
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(fAdvancedBox)
			.Add(fStatus)
			.Add(fRevert)
		.End();
	fReview->Hide();

	fLoader = new Worker(BMessenger(this), kMsgWake);
	fActions = new Worker(BMessenger(this), kMsgWake);

	_LoadWindow();
	fAdvancedBox->SetValue(fAdvanced ? B_CONTROL_ON : B_CONTROL_OFF);
	SetStatus(B_TRANSLATE("Changes apply at once."));
	fPageList->Select(0);

	BMessage pulse(kMsgPulse);
	fPulse = new BMessageRunner(BMessenger(this), &pulse, 1000000);
}


SettingsWindow::~SettingsWindow()
{
	delete fPulse;
	delete fLoader;
	delete fActions;
}


bool
SettingsWindow::QuitRequested()
{
	_SaveWindow();
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}


void
SettingsWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgPage:
		{
			int32 page = fPageList->CurrentSelection();
			if (page < 0) {
				// One page is always open, unless a search is.
				if (fSearch->TextView()->TextLength() == 0 && fPage >= 0)
					fPageList->Select(fPage);
				break;
			}
			if (page != fPage || fCards->VisibleIndex() != 0)
				_SelectPage(page, 0);
			break;
		}
		case kMsgTab:
		{
			int32 index;
			if (fFillingTabs || message->FindInt32("index", &index) != B_OK
				|| index < 0 || index >= (int32)fShownTabs.size()
				|| fShownTabs[index] == fTab) {
				break;
			}
			fTab = fShownTabs[index];
			fReviewing = false;
			_ShowTab();
			break;
		}
		case kMsgSearch:
			_Search();
			break;
		case kMsgHit:
			_OpenHit(fHitList->CurrentSelection());
			break;
		case kMsgAdvanced:
			_SetAdvanced(fAdvancedBox->Value() == B_CONTROL_ON);
			SetStatus(fAdvanced
				? B_TRANSLATE("Advanced settings are shown.")
				: B_TRANSLATE("Advanced settings are hidden."));
			break;
		case kMsgReview:
			fReviewing = !fReviewing;
			_FillReview();
			break;
		case kMsgRevertOne:
		{
			int32 index;
			if (message->FindInt32("index", &index) == B_OK && index >= 0
				&& index < (int32)fReviewed.size()) {
				_Revert(fReviewed[index]);
			}
			break;
		}
		case kMsgRevertAll:
		{
			// Going back to an automatic address makes the changes to the
			// fixed one moot: ask again after each.
			// Twice: where a monitor stands depends on the zoom of the others,
			// which goes back after it.
			for (int pass = 0; pass < 2; pass++) {
				for (const SettingRef& setting : _Changes()) {
					if (!setting->visible || setting->visible())
						_Revert(setting);
				}
			}
			fReviewing = false;
			_FillReview();
			break;
		}
		case kMsgKeep:
			for (const SettingRef& setting : _Changes())
				setting->changed = false;
			fReviewing = false;
			SetStatus(B_TRANSLATE("The changes are kept."));
			_Refresh(false);
			break;
		case kMsgWake:
			fLoader->Drain();
			fActions->Drain();
			break;
		case kMsgRefresh:
			_Refresh(message->GetBool("force", false));
			break;
		case kMsgPulse:
		{
			Tab* tab = _CurrentTab();
			if (tab != NULL && tab->refresh > 0 && !fLoading
				&& fCards->VisibleIndex() == 0 && !IsMinimized()
				&& system_time() - fLastLoad >= tab->refresh) {
				_Load();
			}
			break;
		}
		case kMsgToolsApplied:
			SetStatus(message->GetString("status", ""));
			Reload();
			break;
		case kMsgToolsCancelled:
			break;
		case kMsgOpenTab:
			OpenTab(message->GetString("tab", ""));
			break;
		default:
			BWindow::MessageReceived(message);
	}
}


void
SettingsWindow::Change(const SettingRef& setting, const BString& value)
{
	if (!why_blocked(*setting, fPerson.admin).IsEmpty() || !setting->set)
		return;
	BString now = setting->get ? setting->get() : BString();
	if (now == value)
		return;
	if (!setting->changed && (setting->flags & kSelector) == 0) {
		setting->changed = true;
		setting->original = now;
	}

	if ((setting->flags & kSlow) != 0) {
		BString text(B_TRANSLATE("Changing: %setting%" B_UTF8_ELLIPSIS));
		text.ReplaceFirst("%setting%", setting->label);
		SetStatus(text);
		fActions->Add([this, setting, value]() -> Worker::Done {
			status_t status = setting->set(value);
			return [this, setting, status]() { _Finished(setting, status); };
		});
		return;
	}
	_Finished(setting, setting->set(value));
}


void
SettingsWindow::_Finished(const SettingRef& setting, status_t status)
{
	if (status != B_OK) {
		BString text(status == B_BAD_VALUE
			? B_TRANSLATE("%setting%: that value can't be used.")
			: status == B_PERMISSION_DENIED
				? B_TRANSLATE("%setting%: this account may not change it.")
				: B_TRANSLATE("%setting% was not changed: %error%"));
		text.ReplaceFirst("%setting%", setting->label);
		text.ReplaceFirst("%error%", strerror(status));
		SetStatus(text);
	} else if ((setting->flags & kSelector) == 0)
		SetStatus(B_TRANSLATE("Changes apply at once."));

	Tab* tab = _CurrentTab();
	if (tab != NULL && tab->load)
		_Load();

	// Not here: this may run inside a control that a rebuild would delete.
	BMessage refresh(kMsgRefresh);
	refresh.AddBool("force", true);
	PostMessage(&refresh);
}


void
SettingsWindow::Press(const SettingRef& setting)
{
	if (!setting->press
		|| !why_blocked(*setting, fPerson.admin).IsEmpty()) {
		return;
	}
	status_t status = setting->press(this);
	if (status != B_OK) {
		BString text(B_TRANSLATE("%setting%: %error%"));
		text.ReplaceFirst("%setting%", setting->label);
		text.ReplaceFirst("%error%", strerror(status));
		SetStatus(text);
	}
}


void
SettingsWindow::SetStatus(const char* text)
{
	if (strcmp(fStatus->Text(), text) != 0)
		fStatus->SetText(text);
}


void
SettingsWindow::RunAside(const Worker::Job& job)
{
	fActions->Add([this, job]() -> Worker::Done {
		Worker::Done done = job();
		return [this, done]() {
			if (done)
				done();
			Reload();
		};
	});
}


void
SettingsWindow::Reload()
{
	Tab* tab = _CurrentTab();
	if (tab != NULL && tab->load)
		_Load();
	PostMessage(kMsgRefresh);
}


void
SettingsWindow::OpenTab(const char* id)
{
	BString wanted(id);
	for (size_t i = 0; i < fPages.size(); i++) {
		if (wanted == fPages[i].id) {
			fPageList->Select(i);
			_SelectPage(i, 0);
			return;
		}
		for (size_t j = 0; j < fPages[i].tabs.size(); j++) {
			BString name(fPages[i].id);
			name << "/" << fPages[i].tabs[j].id;
			if (wanted != name)
				continue;
			if (!fPages[i].tabs[j].HasShown(fAdvanced)) {
				fAdvancedBox->SetValue(B_CONTROL_ON);
				fAdvanced = true;
			}
			fPageList->Select(i);
			_SelectPage(i, j);
			return;
		}
	}
}


Tab*
SettingsWindow::_CurrentTab()
{
	if (fPage < 0 || fPage >= (int32)fPages.size())
		return NULL;
	std::vector<Tab>& tabs = fPages[fPage].tabs;
	if (fTab < 0 || fTab >= (int32)tabs.size())
		return NULL;
	return &tabs[fTab];
}


void
SettingsWindow::_SelectPage(int32 page, int32 tab)
{
	fPage = page;
	fReviewing = false;
	if (fSearch->TextView()->TextLength() > 0)
		fSearch->SetText("");
	fCards->SetVisibleItem((int32)0);
	SetStatus(B_TRANSLATE("Changes apply at once."));
	_FillTabs(tab);
}


/*!	Makes the tabs of the open page again. A tab with nothing but advanced
	settings is there only when those are shown.
*/
void
SettingsWindow::_FillTabs(int32 wantedTab)
{
	fFillingTabs = true;
	DisableUpdates();
	fRows.clear();
	fLive.clear();
	fRowState = "";
	while (fTabs->CountTabs() > 0)
		delete fTabs->RemoveTab(0);
	fShownTabs.clear();

	int32 select = 0;
	std::vector<Tab>& tabs = fPages[fPage].tabs;
	for (size_t i = 0; i < tabs.size(); i++) {
		if (!tabs[i].HasShown(fAdvanced))
			continue;
		if ((int32)i == wantedTab)
			select = fShownTabs.size();
		BGroupView* body = new BGroupView(B_VERTICAL, B_USE_DEFAULT_SPACING);
		body->SetName(tabs[i].name);
		body->GroupLayout()->SetInsets(B_USE_WINDOW_SPACING);
		fTabs->AddTab(body);
		fShownTabs.push_back(i);
	}
	if (!fShownTabs.empty()) {
		fTab = fShownTabs[select];
		fTabs->Select(select);
	}
	EnableUpdates();
	// The strip is not drawn again on its own when the first tab stays first.
	fTabs->Invalidate();
	fFillingTabs = false;
	_ShowTab();
}


void
SettingsWindow::_ShowTab()
{
	Tab* tab = _CurrentTab();
	if (tab == NULL)
		return;
	_FillRows();
	_FillReview();
	if (tab->load)
		_Load();
}


BString
SettingsWindow::_RowState() const
{
	BString state;
	const Tab& tab = fPages[fPage].tabs[fTab];
	for (size_t i = 0; i < tab.settings.size(); i++) {
		if (tab.settings[i]->IsShown(fAdvanced))
			state << (int32)i << ",";
	}
	return state;
}


void
SettingsWindow::_FillRows()
{
	Tab* tab = _CurrentTab();
	int32 index = fTabs->Selection();
	if (tab == NULL || index < 0)
		return;
	BGroupView* body = dynamic_cast<BGroupView*>(fTabs->ViewForTab(index));
	if (body == NULL)
		return;

	DisableUpdates();
	fRows.clear();
	fLive.clear();
	while (BView* child = body->ChildAt(0)) {
		child->RemoveSelf();
		delete child;
	}
	BGroupLayout* layout = body->GroupLayout();
	while (layout->CountItems() > 0)
		delete layout->RemoveItem((int32)0);

	fRowState = _RowState();
	float labelWidth = 0;
	for (const SettingRef& setting : tab->settings) {
		if (setting->IsShown(fAdvanced) && setting->kind != kCheck
			&& setting->kind != kNote && setting->kind != kView) {
			labelWidth = std::max(labelWidth,
				be_plain_font->StringWidth(setting->label));
		}
	}
	labelWidth = ceilf(labelWidth + be_control_look->DefaultLabelSpacing());

	bool stretches = false;
	for (const SettingRef& setting : tab->settings) {
		if (!setting->IsShown(fAdvanced))
			continue;
		if (setting->kind == kView) {
			if (setting->make) {
				BView* view = setting->make(this);
				if (LiveView* live = dynamic_cast<LiveView*>(view))
					fLive.push_back(live);
				layout->AddView(view, 100);
				stretches = true;
			}
			continue;
		}
		RowView* row = new RowView(setting, this, labelWidth);
		row->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		layout->AddView(row, 0);
		fRows.push_back(row);
	}
	if (!stretches)
		layout->AddItem(BSpaceLayoutItem::CreateGlue());
	EnableUpdates();
}


void
SettingsWindow::_Refresh(bool force)
{
	Tab* tab = _CurrentTab();
	if (tab == NULL || fCards->VisibleIndex() != 0)
		return;
	// A setting that went away with another choice is no longer a change.
	for (const SettingRef& setting : tab->settings) {
		if (setting->changed && setting->visible && !setting->visible())
			setting->changed = false;
	}
	if (_RowState() != fRowState)
		_FillRows();
	else {
		for (RowView* row : fRows)
			row->Update(force);
		for (LiveView* live : fLive)
			live->Refresh();
	}
	_FillReview();
}


void
SettingsWindow::_Load()
{
	Tab* tab = _CurrentTab();
	if (tab == NULL || !tab->load)
		return;
	int32 serial = ++fLoadSerial;
	fLoading = true;
	std::function<std::function<void()>()> load = tab->load;
	fLoader->Add([this, load, serial]() -> Worker::Done {
		std::function<void()> store = load();
		return [this, store, serial]() {
			if (store)
				store();
			if (serial == fLoadSerial) {
				fLoading = false;
				fLastLoad = system_time();
				_Refresh(false);
			}
		};
	});
}


std::vector<SettingRef>
SettingsWindow::_Changes() const
{
	std::vector<SettingRef> changes;
	if (fPage < 0)
		return changes;
	for (const SettingRef& setting : fPages[fPage].tabs[fTab].settings) {
		if (setting->IsChange()
			&& (!setting->visible || setting->visible())) {
			changes.push_back(setting);
		}
	}
	return changes;
}


/*!	The button says how many changes the open tab has. Pressed, it lists
	each one with its value now and the value it goes back to.
*/
void
SettingsWindow::_FillReview()
{
	std::vector<SettingRef> changes = _Changes();
	if (changes.empty())
		fReviewing = false;

	BString label;
	if (changes.empty())
		label = B_TRANSLATE("Nothing to revert");
	else {
		static BStringFormat format(B_TRANSLATE("{0, plural, "
			"=1{Revert 1 change" B_UTF8_ELLIPSIS "}"
			"other{Revert # changes" B_UTF8_ELLIPSIS "}}"));
		format.Format(label, changes.size());
	}
	if (label != fRevert->Label())
		fRevert->SetLabel(label);
	fRevert->SetEnabled(!changes.empty());

	while (BView* child = fReview->ChildAt(0)) {
		child->RemoveSelf();
		delete child;
	}
	fReviewed.clear();
	if (!fReviewing) {
		if (!fReview->IsHidden(fReview))
			fReview->Hide();
		return;
	}

	fReviewed = changes;
	BGroupLayout* layout = fReview->GroupLayout();
	for (size_t i = 0; i < changes.size(); i++) {
		BString text(B_TRANSLATE("%setting%: now %now%, before %before%"));
		text.ReplaceFirst("%setting%", changes[i]->label);
		text.ReplaceFirst("%now%", changes[i]->Words(changes[i]->get()));
		text.ReplaceFirst("%before%",
			changes[i]->Words(changes[i]->original));
		BMessage* message = new BMessage(kMsgRevertOne);
		message->AddInt32("index", i);
		BGroupView* line = new BGroupView(B_HORIZONTAL);
		BLayoutBuilder::Group<>(line)
			.Add(new BStringView("change", text))
			.AddGlue()
			.Add(new BButton("one", B_TRANSLATE("Revert"), message));
		layout->AddView(line);
	}
	BGroupView* all = new BGroupView(B_HORIZONTAL);
	BLayoutBuilder::Group<>(all)
		.AddGlue()
		.Add(new BButton("keep", B_TRANSLATE("Keep these changes"),
			new BMessage(kMsgKeep)))
		.Add(new BButton("all", B_TRANSLATE("Revert all"),
			new BMessage(kMsgRevertAll)));
	layout->AddView(all);
	if (fReview->IsHidden(fReview))
		fReview->Show();
}


void
SettingsWindow::_Revert(const SettingRef& setting)
{
	BString original = setting->original;
	Change(setting, original);
	BString text(B_TRANSLATE("%setting% is back to %value%."));
	text.ReplaceFirst("%setting%", setting->label);
	text.ReplaceFirst("%value%", setting->Words(original));
	if ((setting->flags & kSlow) == 0 && setting->get() == original) {
		setting->changed = false;
		SetStatus(text);
	}
}


void
SettingsWindow::_Search()
{
	BString wanted(fSearch->Text());
	wanted.Trim();
	fHits.clear();
	fHitList->MakeEmpty();
	if (wanted.IsEmpty()) {
		if (fCards->VisibleIndex() != 0) {
			fCards->SetVisibleItem((int32)0);
			fPageList->Select(fPage);
		}
		return;
	}

	// A setting whose own name matches comes before the rest of its tab.
	for (int pass = 0; pass < 2; pass++) {
		for (size_t i = 0; i < fPages.size(); i++) {
			for (size_t j = 0; j < fPages[i].tabs.size(); j++) {
				const Tab& tab = fPages[i].tabs[j];
				for (const SettingRef& setting : tab.settings) {
					if (setting->kind == kNote || setting->label.IsEmpty())
						continue;
					if ((setting->flags & kWhenThere) != 0
						&& setting->visible && !setting->visible())
						continue;
					bool own = setting->label.IFindFirst(wanted) >= 0;
					BString place(fPages[i].name);
					place << " " << tab.name;
					bool near = place.IFindFirst(wanted) >= 0;
					if (pass == 0 ? !own : own || !near)
						continue;
					BString text(setting->label);
					text << "  (" << fPages[i].name << " " B_UTF8_BULLET " "
						<< tab.name;
					bool advanced = (setting->flags & kAdvanced) != 0;
					if (advanced)
						text << ", " << B_TRANSLATE("advanced");
					text << ")";
					fHitList->AddItem(new PageItem(text));
					fHits.push_back(Hit{(int32)i, (int32)j, advanced});
				}
			}
		}
	}
	fPageList->DeselectAll();
	fCards->SetVisibleItem((int32)1);
	SetStatus(fHits.empty() ? B_TRANSLATE("No setting has that name.")
		: B_TRANSLATE("Choose a setting to open it."));
}


void
SettingsWindow::_OpenHit(int32 index)
{
	if (index < 0 || index >= (int32)fHits.size())
		return;
	Hit hit = fHits[index];
	if (hit.advanced && !fAdvanced) {
		fAdvanced = true;
		fAdvancedBox->SetValue(B_CONTROL_ON);
	}
	SetStatus(B_TRANSLATE("Changes apply at once."));
	_SelectPage(hit.page, hit.tab);
	fPageList->Select(hit.page);
}


void
SettingsWindow::_SetAdvanced(bool advanced)
{
	fAdvanced = advanced;
	if (fPage >= 0 && fCards->VisibleIndex() == 0)
		_FillTabs(fTab);
	_SaveWindow();
}


void
SettingsWindow::_LoadWindow()
{
	BRect frame = Frame();
	bool placed = false;
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK
		&& path.Append(kWindowFile) == B_OK) {
		BFile file(path.Path(), B_READ_ONLY);
		BMessage settings;
		if (file.InitCheck() == B_OK && settings.Unflatten(&file) == B_OK) {
			fAdvanced = settings.GetBool("advanced", false);
			placed = settings.FindRect("frame", &frame) == B_OK
				&& BScreen(this).Frame().Contains(frame.LeftTop());
		}
	}
	ResizeTo(frame.Width(), frame.Height());
	if (placed)
		MoveTo(frame.LeftTop());
	else
		CenterOnScreen();
}


void
SettingsWindow::_SaveWindow()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path, true) != B_OK
		|| path.Append(kWindowFile) != B_OK) {
		return;
	}
	BMessage settings;
	settings.AddBool("advanced", fAdvanced);
	settings.AddRect("frame", Frame());
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() == B_OK)
		settings.Flatten(&file);
}
