#ifndef DEPOT_WINDOW_H
#define DEPOT_WINDOW_H

#include "Catalog.h"

#include <Window.h>

#include <atomic>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

class BBitmap;
class BButton;
class BColumnListView;
class BListView;
class BMenuField;
class BScrollView;
class BStringView;
class BTextControl;
class BTextView;
class BView;

enum {
	kMsgReady = 'Drdy',
	kMsgCategory = 'Dcat',
	kMsgSearch = 'Dsrh',
	kMsgTier = 'Dtir',
	kMsgCycle = 'Dcyc',
	kMsgSelect = 'Dsel',
	kMsgAction = 'Dact',
	kMsgCatalog = 'Dctl',
	kMsgProgress = 'Dprg',
	kMsgFacts = 'Dfct',
	kMsgNeedPass = 'Dnps',
	kMsgDone = 'Ddon',
	kMsgOpen = 'Dopn'
};

class DepotWindow : public BWindow {
public:
								DepotWindow();
								~DepotWindow();

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			void				Ready();
			bool				LoadCached();
			void				RefreshInstalled();
			void				FillCategories();
			void				Refill();
			void				ShowSelected();
			void				ShowHeading();
			void				MarkTier();
			void				LoadPrograms();
			BBitmap*			IconFor(const std::string& name, bool large);
			void				SetDetailVisible(bool on);
			int					CategoryCount(const std::string& category) const;
			bool				CategoryHoldsCli(const std::string& category) const;
			void				StartFetch();
			void				StartAction();
			void				OpenPackage(const std::string& path);
			void				StartHelper(bool remove);
			// Every file the plan needs, dependencies too. False sets
			// the status line.
			bool				PlanInstall(bool update,
									std::vector<DepotPackage>* files);
			void				CloseDownload();
			void				SetStatus(const char* text);
			void				Remember(const std::string& name, bool on,
									const std::string& version);
			const DepotPackage*	FindPackage(const std::string& name) const;
			bool				FindExtra(const std::string& name,
									InstalledPackage* out) const;
			std::string			SelectedName() const;

			BListView*			fCategories;
			BTextControl*		fSearch;
			BColumnListView*	fPackages;
			BStringView*		fName;
			BStringView*		fVersion;
			BTextView*			fSummary;
			BTextView*			fDescription;
			BStringView*		fSize;
			BStringView*		fNetwork;
			BStringView*		fSigned;
			BStringView*		fStatus;
			BStringView*		fUpdated;
			BButton*			fAction;
			BMenuField*			fTierMenu;
			BStringView*		fTierLabel;
			BStringView*		fCommand;
			BScrollView*		fSummaryScroll;
			BScrollView*		fDescriptionScroll;
			BView*				fIconView;
			BBitmap*			fIcon;
			bool				fProgramsLoaded;
			std::map<std::string, std::string> fPrograms;
			std::map<std::string, BBitmap*> fMiniIcons;
			std::map<std::string, BBitmap*> fLargeIcons;
			std::set<std::string> fNoIcon;

			DepotCatalog		fCatalog;
			std::vector<InstalledPackage> fInstalled;
			std::string			fDir;
			std::string			fVersionId;
			std::string			fEtag;
			std::string			fCategory;
			std::string			fTier;
			std::string			fSelected;
			std::string			fFactName;
			std::string			fFactHosts;
			int					fFactNet;
			int					fFactSigned;
			bool				fBusy;
			bool				fFilling;
			bool				fReady;
			bool				fHaveOpened;
			bool				fPicked;
			std::vector<int>	fPkgFds;
			DepotPackage		fOpened;
			std::string			fOpenedPath;
			std::string			fPendingOpen;
			std::vector<std::string> fPkgPaths;
			// The fds are the user's own file, not files from the store.
			bool				fOwnFile;
			bool				fUpdating;
			// "Also installs ...", for the password window. Empty when
			// the plan is the one package.
			std::string			fAlso;
			std::shared_ptr<std::atomic<bool> > fCancel;
};

#endif
