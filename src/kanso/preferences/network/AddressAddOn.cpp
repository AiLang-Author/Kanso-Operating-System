/*
 * Copyright 2015 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, <axeld@pinc-software.de>
 *
 * The IPv4 and IPv6 address editors, built into the Network panel. Upstream
 * ships them as two add-ons on disk. Kanso has no Network Settings add-ons,
 * so the panel creates this one itself.
 */


#include "AddressAddOn.h"

#include <sys/socket.h>

#include <Catalog.h>
#include <NetworkSettingsAddOn.h>

#include "InterfaceAddressView.h"


using namespace BNetworkKit;


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AddressAddOn"


namespace {


class AddressItem : public BNetworkSettingsInterfaceItem {
public:
								AddressItem(int family, const char* label,
									const char* interface,
									BNetworkSettings& settings);
	virtual						~AddressItem();

	virtual BListItem*			ListItem();
	virtual BView*				View();

	virtual	status_t			Revert();
	virtual bool				IsRevertable();

	virtual void				ConfigurationUpdated(const BMessage& message);

private:
			int					fFamily;
			BNetworkSettings&	fSettings;
			BNetworkInterfaceListItem*
								fItem;
			InterfaceAddressView*
								fView;
};


class AddressAddOn : public BNetworkSettingsAddOn {
public:
								AddressAddOn(BNetworkSettings& settings);
	virtual						~AddressAddOn();

	virtual	BNetworkSettingsInterfaceItem*
								CreateNextInterfaceItem(uint32& cookie,
									const char* interface);
};


AddressItem::AddressItem(int family, const char* label,
	const char* interface, BNetworkSettings& settings)
	:
	BNetworkSettingsInterfaceItem(interface),
	fFamily(family),
	fSettings(settings),
	fItem(new BNetworkInterfaceListItem(family, Interface(), label,
		settings)),
	fView(NULL)
{
}


AddressItem::~AddressItem()
{
	if (fView != NULL && fView->Parent() == NULL)
		delete fView;
	delete fItem;
}


BListItem*
AddressItem::ListItem()
{
	return fItem;
}


BView*
AddressItem::View()
{
	if (fView == NULL)
		fView = new InterfaceAddressView(fFamily, Interface(), fSettings);
	return fView;
}


status_t
AddressItem::Revert()
{
	return fView != NULL ? fView->Revert() : B_OK;
}


bool
AddressItem::IsRevertable()
{
	return fView != NULL ? fView->IsRevertable() : false;
}


void
AddressItem::ConfigurationUpdated(const BMessage& message)
{
	if (fView != NULL)
		fView->ConfigurationUpdated(message);
}


AddressAddOn::AddressAddOn(BNetworkSettings& settings)
	:
	BNetworkSettingsAddOn(-1, settings)
{
}


AddressAddOn::~AddressAddOn()
{
}


/*!	Cookie 0 is the IPv4 item, cookie 1 the IPv6 item. */
BNetworkSettingsInterfaceItem*
AddressAddOn::CreateNextInterfaceItem(uint32& cookie, const char* interface)
{
	switch (cookie++) {
		case 0:
			return new AddressItem(AF_INET, B_TRANSLATE("IPv4"), interface,
				Settings());
		case 1:
			return new AddressItem(AF_INET6, B_TRANSLATE("IPv6"), interface,
				Settings());
		default:
			return NULL;
	}
}


}	// namespace


BNetworkSettingsAddOn*
CreateAddressAddOn(BNetworkSettings& settings)
{
	return new AddressAddOn(settings);
}
