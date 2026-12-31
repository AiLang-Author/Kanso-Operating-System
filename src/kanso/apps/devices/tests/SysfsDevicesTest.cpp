#include "SysfsDevices.h"

#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

namespace {

const SysfsDevice*
find_key(const std::vector<SysfsDevice>& devices, const char* key)
{
	for (const SysfsDevice& device : devices) {
		if (device.key == key)
			return &device;
	}
	return nullptr;
}

}  // namespace


TEST(APPS2_Devices, SysfsFixtureNamesDriversAndParents)
{
	std::string root = std::string(APPS2_SYSFS_FIXTURE) + "/sys";
	std::string pci = std::string(APPS2_SYSFS_FIXTURE) + "/pci.ids";
	std::string usb = std::string(APPS2_SYSFS_FIXTURE) + "/usb.ids";
	std::vector<SysfsDevice> devices = parse_sysfs_devices(root, pci, usb);

	const SysfsDevice* host = find_key(devices, "0000:00:00.0");
	ASSERT_NE(host, nullptr);
	EXPECT_NE(host->name.find("Host Bridge"), std::string::npos);
	EXPECT_NE(host->manufacturer.find("Intel"), std::string::npos);
	EXPECT_EQ(host->driver, "pcieport");
	EXPECT_EQ(host->category, kSysfsCatBus);
	EXPECT_EQ(host->bus, kSysfsBusPci);
	EXPECT_TRUE(host->parentKey.empty());

	const SysfsDevice* sata = find_key(devices, "0000:00:1f.2");
	ASSERT_NE(sata, nullptr);
	EXPECT_NE(sata->name.find("SATA"), std::string::npos);
	EXPECT_EQ(sata->driver, "ahci");
	EXPECT_EQ(sata->parentKey, "0000:00:00.0");
	EXPECT_EQ(sata->category, kSysfsCatMass);

	const SysfsDevice* xhci = find_key(devices, "0000:00:1f.3");
	ASSERT_NE(xhci, nullptr);
	EXPECT_EQ(xhci->driver, "xhci_hcd");
	EXPECT_EQ(xhci->category, kSysfsCatSerial);

	const SysfsDevice* display = find_key(devices, "0000:00:02.0");
	ASSERT_NE(display, nullptr);
	EXPECT_EQ(display->parentKey, "0000:00:00.0");
	EXPECT_EQ(display->driver, "unknown");
	EXPECT_EQ(display->category, kSysfsCatDisplay);
	EXPECT_EQ(display->manufacturer, "1234");
	EXPECT_NE(display->name.find("1111"), std::string::npos);
	EXPECT_EQ(display->name.find("Intel"), std::string::npos);

	const SysfsDevice* hub = find_key(devices, "usb1");
	ASSERT_NE(hub, nullptr);
	EXPECT_NE(hub->name.find("Linux Foundation"), std::string::npos);
	EXPECT_NE(hub->name.find("2.0 root hub"), std::string::npos);
	EXPECT_EQ(hub->driver, "hub");
	EXPECT_EQ(hub->category, kSysfsCatBus);
	EXPECT_EQ(hub->bus, kSysfsBusUsb);
	EXPECT_TRUE(hub->parentKey.empty());

	const SysfsDevice* keyboard = find_key(devices, "1-1");
	ASSERT_NE(keyboard, nullptr);
	EXPECT_EQ(keyboard->name, "Test Keyboard");
	EXPECT_EQ(keyboard->manufacturer, "1234");
	EXPECT_EQ(keyboard->driver, "unknown");
	EXPECT_EQ(keyboard->parentKey, "usb1");
	EXPECT_EQ(keyboard->category, kSysfsCatGeneric);
	EXPECT_EQ(find_key(devices, "1-1:1.0"), nullptr);

	const SysfsDevice* acpiRoot = find_key(devices, "LNXSYSTM:00");
	ASSERT_NE(acpiRoot, nullptr);
	EXPECT_EQ(acpiRoot->name, "LNXSYSTM");
	EXPECT_EQ(acpiRoot->category, kSysfsCatAcpi);
	EXPECT_EQ(acpiRoot->bus, kSysfsBusAcpi);
	EXPECT_TRUE(acpiRoot->parentKey.empty());

	const SysfsDevice* bridge = find_key(devices, "PNP0A08:00");
	ASSERT_NE(bridge, nullptr);
	EXPECT_EQ(bridge->parentKey, "LNXSYSTM:00");
	EXPECT_EQ(bridge->category, kSysfsCatAcpi);

	const SysfsDevice* serial = find_key(devices, "serial8250");
	ASSERT_NE(serial, nullptr);
	EXPECT_EQ(serial->driver, "serial8250");
	EXPECT_EQ(serial->bus, kSysfsBusPlatform);
	EXPECT_NE(serial->devPath.find("platform:serial8250"), std::string::npos);
}


TEST(APPS2_Devices, MissingSysRootIsEmpty)
{
	EXPECT_TRUE(parse_sysfs_devices("/no/such/apps2-sysfs", "", "").empty());
}


TEST(APPS2_Devices, MissingIdsStayHex)
{
	std::string root = std::string(APPS2_SYSFS_FIXTURE) + "/sys";
	std::vector<SysfsDevice> devices = parse_sysfs_devices(root, "", "");
	const SysfsDevice* host = find_key(devices, "0000:00:00.0");
	ASSERT_NE(host, nullptr);
	EXPECT_EQ(host->manufacturer, "8086");
	EXPECT_EQ(host->name.find("Intel"), std::string::npos);
	EXPECT_NE(host->name.find("1234"), std::string::npos);
}


// The image has only pci.ids.gz.
TEST(APPS2_Devices, NamesComeFromACompressedListToo)
{
	std::string root = std::string(APPS2_SYSFS_FIXTURE) + "/sys";
	std::ifstream plain(std::string(APPS2_SYSFS_FIXTURE) + "/pci.ids");
	std::string text((std::istreambuf_iterator<char>(plain)),
		std::istreambuf_iterator<char>());
	ASSERT_FALSE(text.empty());
	std::string path = testing::TempDir() + "pci.ids.gz";
	gzFile file = gzopen(path.c_str(), "wb");
	ASSERT_NE(file, nullptr);
	ASSERT_EQ(gzwrite(file, text.data(), text.size()), (int)text.size());
	gzclose(file);

	std::vector<SysfsDevice> devices = parse_sysfs_devices(root, path, "");
	remove(path.c_str());
	const SysfsDevice* host = find_key(devices, "0000:00:00.0");
	ASSERT_NE(host, nullptr);
	EXPECT_NE(host->name.find("Host Bridge"), std::string::npos);
	EXPECT_NE(host->manufacturer.find("Intel"), std::string::npos);
}
