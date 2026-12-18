#ifndef DEPOT_WINDOW_H
#define DEPOT_WINDOW_H

#include "Catalog.h"

#include <Window.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

class BButton;
class BColumnListView;
class BListView;
class BStringView;
class BTextControl;
class BTextView;

enum {
	kMsgReady = 'Drdy',
	kMsgCategory = 'Dcat',
	kMsgSearch = 'Dsrh',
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

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			void				Ready();
			bool				LoadCached();
			void				RefreshInstalled();
			void				FillCategories();
			void				Refill();
			void				ShowSelected();
			void				StartFetch();
			void				StartAction();
			void				OpenPackage(const std::string& path);
			void				StartHelper(bool remove);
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

			DepotCatalog		fCatalog;
			std::vector<InstalledPackage> fInstalled;
			std::string			fDir;
			std::string			fVersionId;
			std::string			fEtag;
			std::string			fCategory;
			std::string			fSelected;
			std::string			fFactName;
			int					fFactNet;
			int					fFactSigned;
			bool				fBusy;
			bool				fFilling;
			bool				fReady;
			bool				fHaveOpened;
			int					fPkgFd;
			DepotPackage		fOpened;
			std::string			fOpenedPath;
			std::string			fPendingOpen;
			std::string			fPkgPath;
			std::shared_ptr<std::atomic<bool> > fCancel;
};

#endif
