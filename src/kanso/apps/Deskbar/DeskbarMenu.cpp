/*
Open Tracker License

Terms and Conditions

Copyright (c) 1991-2000, Be Incorporated. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice applies to all licensees
and shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF TITLE, MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
BE INCORPORATED BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF, OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of Be Incorporated shall not be
used in advertising or otherwise to promote the sale, use or other dealings in
this Software without prior written authorization from Be Incorporated.

Tracker(TM), Be(R), BeOS(R), and BeIA(TM) are trademarks or registered
trademarks of Be Incorporated in the United States and other countries. Other
brand product names are registered trademarks or trademarks of their respective
holders.
All rights reserved.
*/


#include "DeskbarMenu.h"

#include <Debug.h>
#include <Bitmap.h>
#include <Catalog.h>
#include <Dragger.h>
#include <Locale.h>
#include <Menu.h>
#include <MenuItem.h>
#include <Roster.h>

#include "AppListMenu.h"
#include "BarApp.h"
#include "BarView.h"
#include "DeskbarUtils.h"
#include "icons.h"
#include "IconMenuItem.h"
#include "MenuButton.h"
#include "MountMenu.h"
#include "RecentItems.h"
#include "StatusView.h"

#include "tracker_private.h"

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "DeskbarMenu"

#define ROSTER_SIG "application/x-vnd.Be-ROST"

#ifdef MOUNT_MENU_IN_DESKBAR
class DeskbarMountMenu : public BPrivate::MountMenu {
public:
	DeskbarMountMenu(const char* name);
	virtual bool AddDynamicItem(add_state s);
};
#endif	// MOUNT_MENU_IN_DESKBAR

//#define SHOW_RECENT_FIND_ITEMS

namespace BPrivate {
	BMenu* TrackerBuildRecentFindItemsMenu(const char*);
}

using namespace BPrivate;


// The pages of Settings. A click on a page opens Settings there.
static BMenu*
SettingsMenu()
{
	static const struct {
		const char*	tab;
		const char*	name;
		int32		icon;
	} kPages[] = {
		{"personalization", B_TRANSLATE_MARK("Personalization"),
			R_MenuPersonalizationIcon},
		{"display", B_TRANSLATE_MARK("Display"), R_MenuDisplayIcon},
		{"devices", B_TRANSLATE_MARK("Devices & Input"), R_MenuInputIcon},
		{"sound", B_TRANSLATE_MARK("Sound & Video"), R_MenuSoundIcon},
		{"network", B_TRANSLATE_MARK("Network"), R_MenuNetworkIcon},
		{"power", B_TRANSLATE_MARK("Power"), R_MenuPowerPageIcon},
		{"users", B_TRANSLATE_MARK("Users & Security"), R_MenuUsersIcon},
		{"time", B_TRANSLATE_MARK("Language & Time"), R_MenuLanguageIcon},
		{"update", B_TRANSLATE_MARK("System Update"), R_MenuUpdateIcon},
	};

	BMenu* menu = new ButtonMenu(B_TRANSLATE("Settings"));
	for (const auto& page : kPages) {
		BMessage* open = new BMessage(kOpenSettings);
		open->AddString("tab", page.tab);
		menu->AddItem(new MenuButton(B_TRANSLATE_NOCOLLECT(page.name), open,
			page.icon));
	}
	menu->SetTargetForItems(be_app);
	return menu;
}


//	#pragma mark - TDeskbarMenu


TDeskbarMenu::TDeskbarMenu(TBarView* barView)
	:
	BNavMenu("DeskbarMenu", B_REFS_RECEIVED, DefaultTarget()),
	fAddState(kStart),
	fBarView(barView),
	fAppList(false)
{
	BRect margins = MenuButton::Margins();
	SetItemMargins(margins.left, margins.top, margins.right, margins.bottom);
}


void
TDeskbarMenu::AttachedToWindow()
{
	if (fBarView != NULL && fBarView->LockLooper()) {
		if (fBarView->Dragging()) {
			SetTypesList(fBarView->CachedTypesList());
			SetTarget(BMessenger(fBarView));
			SetTrackingHookDeep(this, fBarView->MenuTrackingHook,
				fBarView->GetTrackingHookData());
			fBarView->DragStart();
		} else {
			SetTypesList(NULL);
			SetTarget(DefaultTarget());
			SetTrackingHookDeep(this, NULL, NULL);
		}

		fBarView->UnlockLooper();
	}

	BNavMenu::AttachedToWindow();
}


void
TDeskbarMenu::DetachedFromWindow()
{
	if (fBarView != NULL) {
		BLooper* looper = fBarView->Looper();
		if (looper != NULL && looper->Lock()) {
			fBarView->DragStop();
			looper->Unlock();
		}
	}

	// don't call BNavMenu::DetachedFromWindow
	// it sets the TypesList to NULL
	BMenu::DetachedFromWindow();
}


bool
TDeskbarMenu::StartBuildingItemList()
{
	RemoveItems(0, CountItems(), true);
	fAddState = kStart;
	fAppList = false;
	return BNavMenu::StartBuildingItemList();
}


void
TDeskbarMenu::DoneBuildingItemList()
{
	if (fAppList)
		return;
	if (fItemList->CountItems() <= 0) {
		BMenuItem* item
			= new BMenuItem(B_TRANSLATE("<Deskbar folder is empty>"), 0);
		item->SetEnabled(false);
		AddItem(item);
	} else
		BNavMenu::DoneBuildingItemList();
	AddShutdownMenu();
}


bool
TDeskbarMenu::AddNextItem()
{
	if (fAddState == kStart)
		return AddStandardDeskbarMenuItems();

	TrackingHookData* data = fBarView->GetTrackingHookData();
	if (fAddState == kAddingRecents) {
		static const char* recentTitle[] = {
			B_TRANSLATE_MARK("Documents"),
			B_TRANSLATE_MARK("Folders"),
			B_TRANSLATE_MARK("Programs")};
		static const int32 recentIcon[] = {R_MenuRecentDocumentsIcon,
			R_MenuRecentFoldersIcon, R_MenuRecentProgramsIcon};
		const int recentType[] = {kRecentDocuments, kRecentFolders,
			kRecentApplications};
		const int recentTypes = 3;
		TRecentsMenu* recentItem[recentTypes];

		bool enabled = false;

		for (int i = 0; i < recentTypes; i++) {
			recentItem[i]
				= new TRecentsMenu(B_TRANSLATE_NOCOLLECT(recentTitle[i]),
					fBarView, recentType[i]);

			if (recentItem[i])
				enabled |= recentItem[i]->RecentsEnabled();
		}
		if (enabled) {
			BMenu* recent = new ButtonMenu(B_TRANSLATE("Recent"));

			for (int i = 0; i < recentTypes; i++) {
				if (!recentItem[i])
					continue;

				if (!recentItem[i]->RecentsEnabled()) {
					delete recentItem[i];
					continue;
				}
				recentItem[i]->SetTypesList(TypesList());
				recentItem[i]->SetTarget(Target());
				recent->AddItem(new MenuButton(recentItem[i], NULL,
					recentIcon[i]));

				if (data && fBarView && fBarView->Dragging()) {
					recentItem[i]->InitTrackingHook(data->fTrackingHook,
						&data->fTarget, data->fDragMessage);
				}
			}
			AddItem(new MenuButton(recent, NULL, R_MenuRecentIcon));
		} else {
			for (int i = 0; i < recentTypes; i++)
				delete recentItem[i];
		}

		AddSeparatorItem();
		fAddState = kAddingDeskbarMenu;
		return true;
	}

	if (fAddState == kAddingDeskbarMenu) {
		// The program sections from one FileTree answer. A drag needs the
		// folder menus: they take what is dropped on them.
		if (!fBarView->Dragging() && AddAppListSections(this, Target())) {
			AddShutdownMenu();
			fAppList = true;
			fAddState = kDone;
			return false;
		}

		// keep reentering and adding items
		// until this returns false
		bool done = BNavMenu::AddNextItem();
		BMenuItem* item = ItemAt(CountItems() - 1);
		if (item) {
			BNavMenu* menu = dynamic_cast<BNavMenu*>(item->Menu());
			if (menu) {
				if (data && fBarView->Dragging()) {
					menu->InitTrackingHook(data->fTrackingHook,
						&data->fTarget, data->fDragMessage);
				} else
					menu->InitTrackingHook(0, NULL, NULL);
			}
		}

		if (!done)
			fAddState = kDone;
		return done;
	}

	return false;
}


void
TDeskbarMenu::AddShutdownMenu()
{
	bool dragging = fBarView != NULL && fBarView->Dragging();
	BMenuItem* item;

	AddSeparatorItem();

	BMenu* shutdownMenu = new ButtonMenu(B_TRANSLATE("Shutdown"));

	item = new MenuButton(B_TRANSLATE("Power off"),
		new BMessage(kShutdownSystem), R_MenuPowerIcon);
	item->SetEnabled(!dragging);
	shutdownMenu->AddItem(item);

	item = new MenuButton(B_TRANSLATE("Restart system"),
		new BMessage(kRebootSystem), R_MenuRestartIcon);
	item->SetEnabled(!dragging);
	shutdownMenu->AddItem(item);

	shutdownMenu->AddSeparatorItem();

	item = new MenuButton(B_TRANSLATE("Switch user"),
		new BMessage(kSwitchUser), R_MenuUsersIcon);
	item->SetEnabled(!dragging);
	shutdownMenu->AddItem(item);

	item = new MenuButton(B_TRANSLATE("Sign out"),
		new BMessage(kSignOut), R_MenuSignOutIcon);
	item->SetEnabled(!dragging);
	shutdownMenu->AddItem(item);

	item = new MenuButton(B_TRANSLATE("Suspend"),
		new BMessage(kSuspendSystem), R_MenuRecentIcon);
	item->SetEnabled(!dragging);
	shutdownMenu->AddItem(item);

	item = new MenuButton(B_TRANSLATE("Hibernate"),
		new BMessage(kHibernateSystem), R_MenuPowerPageIcon);
	item->SetEnabled(!dragging);
	shutdownMenu->AddItem(item);

	shutdownMenu->SetTargetForItems(be_app);

	BMessage* message = new BMessage(kShutdownSystem);
	message->AddBool("confirm", true);
	item = new MenuButton(shutdownMenu, message, R_MenuPowerIcon);
	item->SetTarget(be_app);
	AddItem(item);
}


bool
TDeskbarMenu::AddStandardDeskbarMenuItems()
{
	bool dragging = false;
	if (fBarView)
		dragging = fBarView->Dragging();

	BMenuItem* item;

	B_TRANSLATE_MARK_VOID("About Kanso")

	item = new MenuButton(B_TRANSLATE_NOCOLLECT("About Kanso"),
		new BMessage(kShowSplash), R_MenuAboutIcon);
	item->SetEnabled(!dragging);
	AddItem(item);

	item = new MenuButton(SettingsMenu(), new BMessage(kOpenSettings),
		R_MenuSettingsIcon);
	item->SetEnabled(!dragging);
	AddItem(item);

	item = new MenuButton(B_TRANSLATE("Find" B_UTF8_ELLIPSIS),
		new BMessage(kFindButton), R_MenuFindIcon);
	item->SetEnabled(!dragging);
	AddItem(item);

#ifdef MOUNT_MENU_IN_DESKBAR
	DeskbarMountMenu* mountMenu = new DeskbarMountMenu(B_TRANSLATE("Disks"));
	mountMenu->SetEnabled(!dragging);
	AddItem(new MenuButton(mountMenu, NULL, R_MenuDisksIcon));
#endif

	fAddState = kAddingRecents;

	return true;
}


void
TDeskbarMenu::ClearMenuBuildingState()
{
	fAddState = kDone;
	fMenuBuilt = false;
		// force the menu to get rebuilt each time
	BNavMenu::ClearMenuBuildingState();
}


void
TDeskbarMenu::ResetTargets()
{
	// This method does not recurse into submenus
	// and does not affect menu items in submenus.
	// (e.g. "Restart System" and "Power Off")

	BNavMenu::ResetTargets();

	// if we are dragging, set the target to whatever was set
	// else set it to the default (Tracker)
	if (!fBarView->Dragging())
		SetTarget(DefaultTarget());

	// now set the target for the menuitems to the currently
	// set target, which may or may not be tracker
	SetTargetForItems(Target());

	for (int32 i = 0; ; i++) {
		BMenuItem* item = ItemAt(i);
		if (item == NULL)
			break;

		if (item->Message()) {
			switch (item->Message()->what) {
				case kFindButton:
					item->SetTarget(BMessenger(kTrackerSignature));
					break;

				case kShowSplash:
				case kToggleDraggers:
				case kOpenSettings:
				case kConfigQuit:
				case kAlwaysTop:
				case kExpandNewTeams:
				case kHideLabels:
				case kResizeTeamIcons:
				case kSortRunningApps:
				case kTrackerFirst:
				case kRebootSystem:
				case kSuspendSystem:
				case kHibernateSystem:
				case kSwitchUser:
				case kSignOut:
				case kShutdownSystem:
				case kRealignReplicants:
				case kShowHideTime:
				case kShowSeconds:
				case kShowDayOfWeek:
				case kShowTimeZone:
				case kGetClockSettings:
					item->SetTarget(be_app);
					break;
			}
		}
	}
}


BPoint
TDeskbarMenu::ScreenLocation()
{
	bool vertical = fBarView->Vertical();
	int32 expando = fBarView->ExpandoState();
	bool left = fBarView->Left();
	BPoint point;

	BRect rect = Supermenu()->Bounds();
	Supermenu()->ConvertToScreen(&rect);

	if (vertical && expando && left) {
		PRINT(("Left\n"));
		point = rect.RightTop() + BPoint(0, 3);
	} else if (vertical && expando && !left) {
		PRINT(("Right\n"));
		point = rect.LeftTop() - BPoint(Bounds().Width(), 0) + BPoint(0, 3);
	} else
		point = BMenu::ScreenLocation();

	return point;
}


/*static*/
BMessenger
TDeskbarMenu::DefaultTarget()
{
	// Tracker opens documents and folders. A flattened entry_ref carries
	// the directory path, so Tracker can resolve a menu ref it has not
	// opened itself. BarApp launches the ref only when Tracker is down.
	BMessenger target(kTrackerSignature);
	if (target.IsValid())
		return target;

	return BMessenger(be_app);
}


//	#pragma mark -


TRecentsMenu::TRecentsMenu(const char* name, TBarView* bar, int32 which,
		const char* signature, entry_ref* appRef)
	: BNavMenu(name, B_REFS_RECEIVED, TDeskbarMenu::DefaultTarget()),
	fWhich(which),
	fAppRef(NULL),
	fSignature(NULL),
	fRecentsCount(0),
	fRecentsEnabled(false),
	fItemIndex(0),
	fBarView(bar)
{
	TBarApp* app = dynamic_cast<TBarApp*>(be_app);
	if (app == NULL)
		return;

	switch (which) {
		case kRecentDocuments:
			fRecentsCount = app->Settings()->recentDocsCount;
			fRecentsEnabled = app->Settings()->recentDocsEnabled;
			break;
		case kRecentApplications:
			fRecentsCount = app->Settings()->recentAppsCount;
			fRecentsEnabled = app->Settings()->recentAppsEnabled;
			break;
		case kRecentAppDocuments:
			fRecentsCount = app->Settings()->recentDocsCount;
			fRecentsEnabled = app->Settings()->recentDocsEnabled;
			if (signature != NULL)
				fSignature = strdup(signature);
			if (appRef != NULL)
				fAppRef = new entry_ref(*appRef);
			break;
		case kRecentFolders:
			fRecentsCount = app->Settings()->recentFoldersCount;
			fRecentsEnabled = app->Settings()->recentFoldersEnabled;
			break;
	}
}


TRecentsMenu::~TRecentsMenu()
{
	delete fAppRef;
	free(fSignature);
}


void
TRecentsMenu::DetachedFromWindow()
{
	// BNavMenu::DetachedFromWindow sets the TypesList to NULL
	BMenu::DetachedFromWindow();
}


bool
TRecentsMenu::StartBuildingItemList()
{
	RemoveItems(0, CountItems(), true);

	// !! note: don't call inherited from here
	// the navref is not set for this menu
	// but it still needs to be a draggable navmenu
	// simply return true so that AddNextItem is called
	//
	// return BNavMenu::StartBuildingItemList();
	return true;
}


bool
TRecentsMenu::AddNextItem()
{
	if (fRecentsCount > 0 && fRecentsEnabled && AddRecents(fRecentsCount))
		return true;

	fItemIndex = 0;
	return false;
}


bool
TRecentsMenu::AddRecents(int32 count)
{
	if (fItemIndex == 0) {
		fRecentList.MakeEmpty();
		BRoster roster;

		switch (fWhich) {
			case kRecentDocuments:
				roster.GetRecentDocuments(&fRecentList, count);
				break;
			case kRecentApplications:
				roster.GetRecentApps(&fRecentList, count);
				break;
			case kRecentAppDocuments:
				roster.GetRecentDocuments(&fRecentList, count, NULL,
					fSignature);
				break;
			case kRecentFolders:
				roster.GetRecentFolders(&fRecentList, count);
				break;
			default:
				return false;
		}
	}

	for (;;) {
		entry_ref ref;
		if (fRecentList.FindRef("refs", fItemIndex++, &ref) != B_OK)
			break;

		if (ref.name && strlen(ref.name) > 0) {
			Model model(&ref, true);

			if (fWhich != kRecentApplications) {
				BMessage* message = new BMessage(B_REFS_RECEIVED);
				if (fWhich == kRecentAppDocuments) {
					// add application as handler
					message->AddRef("handler", fAppRef);
				}

				ModelMenuItem* item = BNavMenu::NewModelItem(&model,
					message, Target(), false, NULL, TypesList());

				if (item)
					AddItem(item);
			} else {
				// The application items expand to a list of recent documents
				// for that application - so they must be handled extra
				BFile file(&ref, B_READ_ONLY);
				char signature[B_MIME_TYPE_LENGTH];

				BAppFileInfo appInfo(&file);
				if (appInfo.InitCheck() != B_OK
					|| appInfo.GetSignature(signature) != B_OK)
					continue;

				ModelMenuItem* item = NULL;
				BMessage doc;
				be_roster->GetRecentDocuments(&doc, 1, NULL, signature);
					// ToDo: check if the documents do exist at all to
					//		avoid the creation of the submenu.

				if (doc.CountNames(B_REF_TYPE) > 0) {
					// create recents menu that will contain the recent docs of
					// this app
					TRecentsMenu* docs = new TRecentsMenu(model.Name(),
						fBarView, kRecentAppDocuments, signature, &ref);
					docs->SetTypesList(TypesList());
					docs->SetTarget(Target());

					item = new ModelMenuItem(&model, docs);
				} else
					item = new ModelMenuItem(&model, model.Name(), NULL);

				if (item) {
					// add refs-message so that the recent app can be launched
					BMessage* msg = new BMessage(B_REFS_RECEIVED);
					msg->AddRef("refs", &ref);
					item->SetMessage(msg);
					item->SetTarget(Target());

					AddItem(item);
				}
			}

			// return true so that we know to reenter this list
			return true;
		}
	}

	// return false if we are done with this list
	return false;
}


void
TRecentsMenu::DoneBuildingItemList()
{
	// !! note: don't call inherited here
	// the object list is not built
	// and this list does not need to be sorted
	// BNavMenu::DoneBuildingItemList();

	if (CountItems() > 0)
		SetTargetForItems(Target());
}


void
TRecentsMenu::ClearMenuBuildingState()
{
	fMenuBuilt = false;
	BNavMenu::ClearMenuBuildingState();
}


void
TRecentsMenu::ResetTargets()
{
	BNavMenu::ResetTargets();

	// if we are dragging, set the target to whatever was set
	// else set it to the default (Tracker)
	if (!fBarView->Dragging())
		SetTarget(TDeskbarMenu::DefaultTarget());

	// now set the target for the menuitems to the currently
	// set target, which may or may not be tracker
	SetTargetForItems(Target());
}


//	#pragma mark - DeskbarMountMenu


#ifdef MOUNT_MENU_IN_DESKBAR
DeskbarMountMenu::DeskbarMountMenu(const char* name)
	: BPrivate::MountMenu(name)
{
}


bool
DeskbarMountMenu::AddDynamicItem(add_state s)
{
	BPrivate::MountMenu::AddDynamicItem(s);

	SetTargetForItems(BMessenger(kTrackerSignature));

	return false;
}
#endif	// MOUNT_MENU_IN_DESKBAR
