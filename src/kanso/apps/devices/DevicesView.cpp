/*
 * Devices from Linux sysfs. There is no Kanso device manager and this
 * panel does not unbind kernel drivers.
 */

#include "DevicesView.h"

#include "SysfsDevices.h"

#include <Alert.h>
#include <Button.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StringView.h>

#include <cstdlib>
#include <map>
#include <string>
#include <unistd.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "DevicesView"


namespace {

std::string
first_ids(const char* envName, const char* const* fallbacks)
{
	const char* env = std::getenv(envName);
	if (env != nullptr && env[0] != '\0')
		return env;
	for (int i = 0; fallbacks[i] != nullptr; i++) {
		if (access(fallbacks[i], R_OK) == 0)
			return fallbacks[i];
	}
	return std::string();
}

const char* kPciIds[] = {
	"/usr/share/hwdata/pci.ids",
	"/usr/share/misc/pci.ids",
	"/usr/share/pci.ids",
	"/usr/share/pci.ids.gz",
	nullptr
};

const char* kUsbIds[] = {
	"/usr/share/hwdata/usb.ids",
	"/usr/share/misc/usb.ids",
	"/usr/share/usb.ids",
	nullptr
};

}  // namespace


DevicesView::DevicesView(OrderByType orderBy)
	:
	BView("Devices", B_WILL_DRAW),
	fDevicesOutline(nullptr),
	fAttributesView(nullptr),
	fOrderByMenu(nullptr),
	fByBus(nullptr),
	fByCategory(nullptr),
	fByConnection(nullptr),
	fFilterControl(nullptr),
	fBlockButton(nullptr),
	fNotice(nullptr),
	fOrderBy(orderBy),
	fScanned(false)
{
	fDevicesOutline = new BOutlineListView("devices");
	fDevicesOutline->SetSelectionMessage(new BMessage(kMsgSelectionChanged));
	BScrollView* scroll = new BScrollView("devices scroll", fDevicesOutline, 0,
		false, true, B_FANCY_BORDER);

	fAttributesView = new PropertyList("attributes");

	BPopUpMenu* menu = new BPopUpMenu(B_TRANSLATE("Order"));
	fByBus = new BMenuItem(B_TRANSLATE("Bus"), new BMessage(kMsgOrderBus));
	fByCategory = new BMenuItem(B_TRANSLATE("Category"),
		new BMessage(kMsgOrderCategory));
	fByConnection = new BMenuItem(B_TRANSLATE("Connection"),
		new BMessage(kMsgOrderConnection));
	menu->AddItem(fByBus);
	menu->AddItem(fByCategory);
	menu->AddItem(fByConnection);
	fOrderByMenu = new BMenuField("order", B_TRANSLATE("Order by:"), menu);

	fFilterControl = new BTextControl("filter", B_TRANSLATE("Filter:"), "",
		new BMessage(kMsgFilterChanged));
	BButton* refresh = new BButton("refresh", B_TRANSLATE("Refresh"),
		new BMessage(kMsgRefresh));
	fBlockButton = new BButton("block", B_TRANSLATE("Block driver"),
		new BMessage(kMsgToggleDriver));
	fBlockButton->SetEnabled(false);

	fNotice = new BStringView("notice",
		B_TRANSLATE("Linux drivers are not blocked from this panel."));

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_SMALL_INSETS)
		.AddGroup(B_HORIZONTAL, B_USE_SMALL_SPACING)
			.Add(fOrderByMenu)
			.Add(fFilterControl)
			.Add(refresh)
			.Add(fBlockButton)
		.End()
		.AddGroup(B_HORIZONTAL, B_USE_SMALL_SPACING)
			.Add(scroll, 1)
			.Add(fAttributesView, 1)
		.End()
		.Add(fNotice);

	_SetOrderBy(fOrderBy);
}


DevicesView::~DevicesView()
{
	// The window has already torn down its views here; fDevicesOutline
	// may be gone. The outline does not own its items, so only the
	// devices are deleted, as upstream DeleteDevices() does.
	_DeleteDevices();
}


void
DevicesView::AttachedToWindow()
{
	BView::AttachedToWindow();
	fDevicesOutline->SetTarget(this);
	fOrderByMenu->Menu()->SetTargetForItems(this);
	fFilterControl->SetTarget(this);
	fBlockButton->SetTarget(this);
	if (Parent() != nullptr)
		SetViewColor(Parent()->ViewColor());
	if (!fScanned) {
		fScanned = true;
		RescanDevices();
	}
}


void
DevicesView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgRefresh:
			RescanDevices();
			break;
		case kMsgOrderBus:
			_SetOrderBy(ORDER_BY_BUS);
			break;
		case kMsgOrderCategory:
			_SetOrderBy(ORDER_BY_CATEGORY);
			break;
		case kMsgOrderConnection:
			_SetOrderBy(ORDER_BY_CONNECTION);
			break;
		case kMsgFilterChanged:
			fFilter.SetTo(fFilterControl->Text());
			_FillOutline();
			break;
		case kMsgClearFilter:
			fFilter.Truncate(0);
			fFilterControl->SetText("");
			_FillOutline();
			break;
		case kMsgSelectionChanged:
			_ShowSelection();
			break;
		case kMsgToggleDriver:
			_ShowInfo(B_TRANSLATE(
				"Linux drivers are not unbound from this panel."));
			break;
		case kMsgReboot:
		case kMsgReportCompatibility:
		case kMsgGenerateSysInfo:
			_ShowInfo(B_TRANSLATE(
				"This panel does not reboot the machine or write a Kanso device report."));
			break;
		default:
			BView::MessageReceived(message);
			break;
	}
}


void
DevicesView::RescanDevices()
{
	_ClearDevices();

	const char* rootEnv = std::getenv("KANSO_SYSFS_ROOT");
	std::string root = (rootEnv != nullptr && rootEnv[0] != '\0')
		? rootEnv : "/sys";
	std::vector<SysfsDevice> parsed = parse_sysfs_devices(root,
		first_ids("KANSO_PCI_IDS", kPciIds),
		first_ids("KANSO_USB_IDS", kUsbIds));

	for (const SysfsDevice& item : parsed) {
		Device* device = new Device(nullptr, _Bus(item.bus),
			_Category(item.category), item.name.c_str(),
			item.manufacturer.c_str(), item.driver.c_str(),
			item.devPath.c_str());
		device->SetAttribute("Sysfs key", item.key.c_str());
		device->SetAttribute("Parent key", item.parentKey.c_str());
		device->SetAttribute("Bus", _BusName(device->GetBusType()));
		int category = item.category;
		if (category >= 0 && category < kCategoryStringLength)
			device->SetAttribute("Category", kCategoryString[category]);
		fDevices.push_back(device);
	}

	std::map<std::string, Device*> byKey;
	for (Device* device : fDevices) {
		BString key = device->GetAttribute("Sysfs key").fValue;
		if (key.Length() > 0)
			byKey[key.String()] = device;
	}
	for (Device* device : fDevices) {
		BString parent = device->GetAttribute("Parent key").fValue;
		if (parent.Length() == 0)
			continue;
		auto it = byKey.find(parent.String());
		if (it != byKey.end() && it->second != device)
			device->SetPhysicalParent(it->second);
	}

	_FillOutline();
	_ShowSelection();
}


void
DevicesView::_ClearDevices()
{
	if (fDevicesOutline != nullptr) {
		while (BListItem* item = fDevicesOutline->FullListItemAt(0))
			fDevicesOutline->RemoveItem(item);
	}
	_DeleteDevices();
}


void
DevicesView::_DeleteDevices()
{
	for (Device* device : fSynthetic)
		delete device;
	fSynthetic.clear();
	for (Device* device : fDevices)
		delete device;
	fDevices.clear();
}


Device*
DevicesView::_MakeSynthetic(const char* name, BusType bus, Category category)
{
	Device* device = new Device(nullptr, bus, category, name, "", "none", "");
	fSynthetic.push_back(device);
	return device;
}


bool
DevicesView::_Matches(Device* device) const
{
	if (fFilter.Length() == 0)
		return true;
	BString blob = device->GetName();
	blob << " " << device->GetManufacturer();
	blob << " " << device->GetDriverUsed();
	return blob.IFindFirst(fFilter) >= 0;
}


bool
DevicesView::_Visible(Device* device, int depth) const
{
	if (depth > 32)
		return false;
	if (_Matches(device))
		return true;
	for (Device* other : fDevices) {
		if (other->GetPhysicalParent() == device && _Visible(other, depth + 1))
			return true;
	}
	return false;
}


void
DevicesView::_FillOutline()
{
	while (BListItem* item = fDevicesOutline->FullListItemAt(0))
		fDevicesOutline->RemoveItem(item);
	for (Device* device : fSynthetic)
		delete device;
	fSynthetic.clear();

	Device* computer = _MakeSynthetic(B_TRANSLATE("Computer"), BUS_NONE,
		CAT_COMPUTER);
	fDevicesOutline->AddItem(computer);

	if (fOrderBy == ORDER_BY_CATEGORY) {
		std::map<int, Device*> groups;
		for (Device* device : fDevices) {
			if (!_Visible(device, 0))
				continue;
			int category = device->GetCategory();
			if (groups.find(category) == groups.end()) {
				const char* label = (category >= 0
						&& category < kCategoryStringLength)
					? kCategoryString[category]
					: B_TRANSLATE("Other");
				Device* group = _MakeSynthetic(label, BUS_NONE,
					_Category(category));
				fDevicesOutline->AddUnder(group, computer);
				groups[category] = group;
			}
			fDevicesOutline->AddUnder(device, groups[category]);
		}
		return;
	}

	std::map<int, Device*> buses;
	for (Device* device : fDevices) {
		int bus = device->GetBusType();
		if (buses.find(bus) != buses.end())
			continue;
		Device* node = _MakeSynthetic(_BusName(device->GetBusType()),
			device->GetBusType(), CAT_BUS);
		fDevicesOutline->AddUnder(node, computer);
		buses[bus] = node;
	}

	if (fOrderBy == ORDER_BY_BUS) {
		for (Device* device : fDevices) {
			if (!_Visible(device, 0))
				continue;
			fDevicesOutline->AddUnder(device, buses[device->GetBusType()]);
		}
		return;
	}

	std::map<Device*, bool> placed;
	bool progress = true;
	while (progress) {
		progress = false;
		for (Device* device : fDevices) {
			if (placed[device] || !_Visible(device, 0))
				continue;
			Device* parent = device->GetPhysicalParent();
			Device* under = nullptr;
			if (parent == nullptr)
				under = buses[device->GetBusType()];
			else if (placed[parent])
				under = parent;
			else
				continue;
			fDevicesOutline->AddUnder(device, under);
			placed[device] = true;
			progress = true;
		}
	}
	for (Device* device : fDevices) {
		if (placed[device] || !_Visible(device, 0))
			continue;
		fDevicesOutline->AddUnder(device, buses[device->GetBusType()]);
	}
}


void
DevicesView::_ShowSelection()
{
	int32 selected = fDevicesOutline->CurrentSelection();
	if (selected < 0) {
		fAttributesView->Clear();
		return;
	}
	Device* device = static_cast<Device*>(fDevicesOutline->ItemAt(selected));
	if (device == nullptr) {
		fAttributesView->Clear();
		return;
	}
	fAttributesView->AddAttributes(device->GetAllAttributes());
}


void
DevicesView::_ShowInfo(const char* text)
{
	BAlert* alert = new BAlert("devices", text, B_TRANSLATE("OK"));
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(nullptr);
}


void
DevicesView::_SetOrderBy(OrderByType orderBy)
{
	fOrderBy = orderBy;
	if (fByBus != nullptr)
		fByBus->SetMarked(orderBy == ORDER_BY_BUS);
	if (fByCategory != nullptr)
		fByCategory->SetMarked(orderBy == ORDER_BY_CATEGORY);
	if (fByConnection != nullptr)
		fByConnection->SetMarked(orderBy == ORDER_BY_CONNECTION);
	if (fScanned)
		_FillOutline();
}


BusType
DevicesView::_Bus(int code)
{
	switch (code) {
		case BUS_ISA:
			return BUS_ISA;
		case BUS_PCI:
			return BUS_PCI;
		case BUS_SCSI:
			return BUS_SCSI;
		case BUS_ACPI:
			return BUS_ACPI;
		case BUS_USB:
			return BUS_USB;
		case BUS_PLATFORM:
			return BUS_PLATFORM;
		default:
			return BUS_NONE;
	}
}


Category
DevicesView::_Category(int code)
{
	if (code >= CAT_NONE && code <= CAT_ACPI)
		return static_cast<Category>(code);
	return CAT_GENERIC;
}


const char*
DevicesView::_BusName(BusType bus)
{
	switch (bus) {
		case BUS_PCI:
			return B_TRANSLATE("PCI bus");
		case BUS_USB:
			return B_TRANSLATE("USB bus");
		case BUS_ACPI:
			return B_TRANSLATE("ACPI bus");
		case BUS_PLATFORM:
			return B_TRANSLATE("Platform bus");
		case BUS_ISA:
			return B_TRANSLATE("ISA bus");
		case BUS_SCSI:
			return B_TRANSLATE("SCSI bus");
		default:
			return B_TRANSLATE("Other bus");
	}
}
