/*
 * Copyright 2008-2026 Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT license.
 */
#ifndef DEVICESVIEW_H
#define DEVICESVIEW_H


#include <MenuField.h>
#include <MenuItem.h>
#include <OutlineListView.h>
#include <String.h>
#include <TextControl.h>
#include <View.h>

#include <vector>

#include "Device.h"
#include "PropertyList.h"

class BButton;
class BStringView;

static const uint32 kMsgRefresh				= 'refr';
static const uint32 kMsgReportCompatibility	= 'repo';
static const uint32 kMsgGenerateSysInfo		= 'sysi';
static const uint32 kMsgSelectionChanged	= 'selc';
static const uint32 kMsgOrderBus			= 'obus';
static const uint32 kMsgOrderCategory		= 'ocat';
static const uint32 kMsgOrderConnection		= 'ocon';
static const uint32 kMsgToggleDriver		= 'disd';
static const uint32 kMsgReboot				= 'rebt';
static const uint32 kMsgFilterChanged		= 'fltr';
static const uint32 kMsgClearFilter			= 'clrf';

typedef enum {
	ORDER_BY_BUS,
	ORDER_BY_CATEGORY,
	ORDER_BY_CONNECTION
} OrderByType;


class DevicesView : public BView {
public:
								DevicesView(OrderByType orderBy = ORDER_BY_CATEGORY);
								~DevicesView();

			OrderByType			OrderBy() const { return fOrderBy; }

	virtual void				AttachedToWindow();
	virtual void				MessageReceived(BMessage* message);
			void				RescanDevices();

private:
			void				_ClearDevices();
			void				_DeleteDevices();
			void				_FillOutline();
			Device*				_MakeSynthetic(const char* name, BusType bus,
									Category category);
			bool				_Matches(Device* device) const;
			bool				_Visible(Device* device, int depth) const;
			void				_ShowSelection();
			void				_ShowInfo(const char* text);
			void				_SetOrderBy(OrderByType orderBy);
	static	BusType				_Bus(int code);
	static	Category			_Category(int code);
	static	const char*			_BusName(BusType bus);

			BOutlineListView*	fDevicesOutline;
			PropertyList*		fAttributesView;
			BMenuField*			fOrderByMenu;
			BMenuItem*			fByBus;
			BMenuItem*			fByCategory;
			BMenuItem*			fByConnection;
			BTextControl*		fFilterControl;
			BButton*			fBlockButton;
			BStringView*		fNotice;
			std::vector<Device*>	fDevices;
			std::vector<Device*>	fSynthetic;
			OrderByType			fOrderBy;
			BString				fFilter;
			bool				fScanned;
};

#endif
