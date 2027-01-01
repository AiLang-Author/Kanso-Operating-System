#include "DRMPick.h"
#include "FramebufferPick.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <gtest/gtest.h>

#ifndef KANSO_FIRST_NIC
#error KANSO_FIRST_NIC
#endif
#ifndef KANSO_INSTALL
#error KANSO_INSTALL
#endif

namespace {

std::string TmpDir() {
	char tmpl[] = "/tmp/kanso-hw-test-XXXXXX";
	char* dir = mkdtemp(tmpl);
	if (dir == nullptr)
		return "";
	return dir;
}

void WriteFile(const std::string& path, const std::string& body) {
	std::ofstream out(path.c_str());
	out << body;
}

void MakeNic(const std::string& root, const char* name, bool device, bool wireless) {
	std::string dir = root + "/class/net/" + name;
	mkdir(dir.c_str(), 0755);
	if (device) {
		std::string target = root + "/devnode";
		WriteFile(target, "x");
		symlink(target.c_str(), (dir + "/device").c_str());
	}
	if (wireless)
		mkdir((dir + "/wireless").c_str(), 0755);
}

struct RunResult {
	int status;
	std::string out;
};

RunResult RunInstall(const std::string& table, const std::string& confirm,
	const std::string& args, const std::string& extraEnv) {
	std::string cmd = extraEnv;
	if (!cmd.empty())
		cmd += " ";
	if (!table.empty())
		cmd += "KANSO_INSTALL_TABLE='" + table + "' ";
	if (!confirm.empty())
		cmd += "KANSO_INSTALL_CONFIRM='" + confirm + "' ";
	cmd += std::string(KANSO_INSTALL) + " " + args + " </dev/null 2>&1";
	RunResult result;
	result.status = 1;
	FILE* pipe = popen(cmd.c_str(), "r");
	if (pipe == nullptr)
		return result;
	char buf[256];
	while (fgets(buf, sizeof(buf), pipe) != nullptr)
		result.out += buf;
	int rc = pclose(pipe);
	if (WIFEXITED(rc))
		result.status = WEXITSTATUS(rc);
	else
		result.status = rc;
	return result;
}

}  // namespace

TEST(HW_FirstNic, PicksLowestWiredName) {
	std::string root = TmpDir();
	ASSERT_FALSE(root.empty());
	mkdir((root + "/class").c_str(), 0755);
	mkdir((root + "/class/net").c_str(), 0755);
	MakeNic(root, "wlan0", true, true);
	MakeNic(root, "lo", false, false);
	MakeNic(root, "eth10", true, false);
	MakeNic(root, "eth2", true, false);

	std::string cmd = std::string(KANSO_FIRST_NIC) + " --sysfs '" + root + "'";
	FILE* pipe = popen(cmd.c_str(), "r");
	ASSERT_NE(pipe, nullptr);
	char buf[64];
	ASSERT_NE(fgets(buf, sizeof(buf), pipe), nullptr);
	int rc = pclose(pipe);
	EXPECT_EQ(WEXITSTATUS(rc), 0);
	EXPECT_STREQ(buf, "eth10\n");
	std::string cleanup = "rm -rf '" + root + "'";
	int rm = system(cleanup.c_str());
	EXPECT_EQ(rm, 0);
}

TEST(HW_FirstNic, EmptyWhenOnlyWireless) {
	std::string root = TmpDir();
	ASSERT_FALSE(root.empty());
	mkdir((root + "/class").c_str(), 0755);
	mkdir((root + "/class/net").c_str(), 0755);
	MakeNic(root, "wlan0", true, true);
	std::string cmd = std::string(KANSO_FIRST_NIC) + " --sysfs '" + root + "'";
	FILE* pipe = popen(cmd.c_str(), "r");
	ASSERT_NE(pipe, nullptr);
	char buf[64];
	char* got = fgets(buf, sizeof(buf), pipe);
	int rc = pclose(pipe);
	EXPECT_EQ(got, nullptr);
	EXPECT_EQ(WEXITSTATUS(rc), 0);
	std::string cleanup = "rm -rf '" + root + "'";
	EXPECT_EQ(system(cleanup.c_str()), 0);
}

TEST(HW_Framebuffer, PrefersLaterRealNode) {
	std::string root = TmpDir();
	ASSERT_FALSE(root.empty());
	mkdir((root + "/fb0").c_str(), 0755);
	mkdir((root + "/fb1").c_str(), 0755);
	WriteFile(root + "/fb0/name", "simpledrmdrmfb\n");
	WriteFile(root + "/fb1/name", "bochsdrmfb\n");
	kanso::FramebufferChoice choice;
	ASSERT_EQ(kanso::PickFramebuffer(root.c_str(), &choice), 0);
	EXPECT_STREQ(choice.path, "/dev/fb1");
	EXPECT_STREQ(choice.name, "bochsdrmfb");
	EXPECT_EQ(choice.score, 100);
	EXPECT_EQ(system(("rm -rf '" + root + "'").c_str()), 0);
}

TEST(HW_Framebuffer, TieKeepsLowestIndex) {
	std::string root = TmpDir();
	ASSERT_FALSE(root.empty());
	mkdir((root + "/fb0").c_str(), 0755);
	mkdir((root + "/fb1").c_str(), 0755);
	WriteFile(root + "/fb0/name", "EFI VGA\n");
	WriteFile(root + "/fb1/name", "simple-framebuffer\n");
	kanso::FramebufferChoice choice;
	ASSERT_EQ(kanso::PickFramebuffer(root.c_str(), &choice), 0);
	EXPECT_EQ(choice.index, 0);
	EXPECT_EQ(choice.score, 10);
	EXPECT_EQ(kanso::FramebufferScore(""), 40);
	EXPECT_EQ(kanso::FramebufferScore("amdgpudrmfb"), 100);
	EXPECT_EQ(system(("rm -rf '" + root + "'").c_str()), 0);
}

TEST(HW_Framebuffer, SwitchesWhenNameReusedOrNodeGone) {
	kanso::FramebufferChoice next;
	std::memset(&next, 0, sizeof(next));
	std::snprintf(next.path, sizeof(next.path), "/dev/fb0");
	std::snprintf(next.name, sizeof(next.name), "amdgpudrmfb");
	next.score = 100;
	next.index = 0;
	EXPECT_TRUE(kanso::FramebufferShouldSwitch("/dev/fb0", "simpledrmdrmfb", 10,
		&next, true));
	next.score = 10;
	std::snprintf(next.name, sizeof(next.name), "EFI VGA");
	EXPECT_FALSE(kanso::FramebufferShouldSwitch("/dev/fb1", "simpledrmdrmfb", 10,
		&next, true));
	EXPECT_TRUE(kanso::FramebufferShouldSwitch("/dev/fb1", "simpledrmdrmfb", 100,
		&next, false));
	EXPECT_FALSE(kanso::FramebufferShouldSwitch("/dev/fb0", "amdgpudrmfb", 100,
		&next, true));
	next.score = 100;
	std::snprintf(next.name, sizeof(next.name), "amdgpudrmfb");
	EXPECT_FALSE(kanso::FramebufferShouldSwitch("/dev/fb0", "amdgpudrmfb", 100,
		&next, true));
	EXPECT_FALSE(kanso::FramebufferShouldSwitch("/dev/fb0", "simpledrmdrmfb", 10,
		nullptr, false));
}

TEST(HW_Install, RefusesNoDevice) {
	RunResult r = RunInstall("", "", "--check", "");
	EXPECT_EQ(r.status, 2);
}

TEST(HW_Install, BiosConfigIsSilent) {
	RunResult r = RunInstall("", "",
		"--bios-config 52454e4b-2222-4222-8222-222222222222", "");
	EXPECT_EQ(r.status, 0) << r.out;
	EXPECT_NE(r.out.find(
		"linux /bzImage root=PARTUUID=52454e4b-2222-4222-8222-222222222222 "),
		std::string::npos) << r.out;
	EXPECT_EQ(r.out.find("menuentry"), std::string::npos) << r.out;
	EXPECT_EQ(r.out.find("timeout"), std::string::npos) << r.out;
	EXPECT_EQ(r.out.find("terminal"), std::string::npos) << r.out;
	EXPECT_EQ(r.out.find("grub.cfg"), std::string::npos) << r.out;
	EXPECT_NE(r.out.find("\nboot\n"), std::string::npos) << r.out;

	RunResult bad = RunInstall("", "", "--bios-config not-a-uuid", "");
	EXPECT_EQ(bad.status, 7) << bad.out;
}

TEST(HW_Install, ListOmitsBootDisk) {
	std::string root = TmpDir();
	ASSERT_FALSE(root.empty());
	std::string table = root + "/table";
	WriteFile(table,
		"/dev/sda|QEMU HARDDISK|8G|3|1\n/dev/sdb|QEMU HARDDISK|4G|0|0\n");
	RunResult r = RunInstall(table, "", "--list", "");
	EXPECT_EQ(r.status, 0) << r.out;
	EXPECT_EQ(r.out.find("/dev/sda"), std::string::npos) << r.out;
	// Path, model, size, partition count, size in bytes (0 from a table).
	EXPECT_NE(r.out.find("/dev/sdb\tQEMU HARDDISK\t4G\t0\t0\n"), std::string::npos)
		<< r.out;
	EXPECT_EQ(system(("rm -rf '" + root + "'").c_str()), 0);
}

TEST(HW_Install, RefusesBootDisk) {
	std::string root = TmpDir();
	ASSERT_FALSE(root.empty());
	std::string table = root + "/table";
	WriteFile(table, "/dev/sda|QEMU HARDDISK|8G|3|1\n/dev/sdb|QEMU HARDDISK|4G|0|0\n");
	RunResult r = RunInstall(table, "/dev/sda", "--check /dev/sda", "");
	EXPECT_EQ(r.status, 3) << r.out;
	EXPECT_EQ(system(("rm -rf '" + root + "'").c_str()), 0);
}

TEST(HW_Install, RefusesUnknownAndUnconfirmed) {
	std::string root = TmpDir();
	ASSERT_FALSE(root.empty());
	std::string table = root + "/table";
	WriteFile(table, "/dev/sdb|QEMU HARDDISK|4G|0|0\n");
	std::string marker = root + "/WROTE";
	std::string bin = root + "/bin";
	mkdir(bin.c_str(), 0755);
	WriteFile(bin + "/sfdisk", "#!/bin/sh\ntouch '" + marker + "'\n");
	chmod((bin + "/sfdisk").c_str(), 0755);
	const char* hostPath = getenv("PATH");
	if (hostPath == nullptr)
		hostPath = "/usr/bin:/bin";
	std::string pathEnv = "PATH=" + bin + ":" + hostPath;

	RunResult unknown = RunInstall(table, "", "--check /dev/sdc", pathEnv);
	EXPECT_EQ(unknown.status, 4) << unknown.out;

	RunResult unconfirmed = RunInstall(table, "", "--check /dev/sdb", pathEnv);
	EXPECT_EQ(unconfirmed.status, 5) << unconfirmed.out;
	EXPECT_NE(unconfirmed.out.find("model QEMU HARDDISK"), std::string::npos);

	RunResult ok = RunInstall(table, "/dev/sdb", "--check /dev/sdb", pathEnv);
	EXPECT_EQ(ok.status, 0) << ok.out;

	RunResult apply = RunInstall(table, "/dev/sdb", "--apply /dev/sdb", pathEnv);
	EXPECT_EQ(apply.status, 6) << apply.out;

	struct stat st;
	EXPECT_NE(stat(marker.c_str(), &st), 0);
	EXPECT_EQ(system(("rm -rf '" + root + "'").c_str()), 0);
}

namespace {

struct DrmTree {
	std::string root;
	std::string drm;
};

DrmTree MakeDrmTree() {
	DrmTree tree;
	tree.root = TmpDir();
	if (tree.root.empty())
		return tree;
	tree.drm = tree.root + "/drm";
	mkdir((tree.root + "/devices").c_str(), 0755);
	mkdir((tree.root + "/drivers").c_str(), 0755);
	mkdir(tree.drm.c_str(), 0755);
	return tree;
}

void MakeDevice(const DrmTree& tree, const char* name) {
	std::string device = tree.root + "/devices/" + name;
	std::string driver = tree.root + "/drivers/" + name;
	mkdir(device.c_str(), 0755);
	WriteFile(driver, "x");
	symlink(driver.c_str(), (device + "/driver").c_str());
}

void MakeCard(const DrmTree& tree, int index, const char* name, const char* status) {
	MakeDevice(tree, name);
	std::string card = tree.drm + "/card" + std::to_string(index);
	mkdir(card.c_str(), 0755);
	symlink((tree.root + "/devices/" + name).c_str(), (card + "/device").c_str());
	if (status == nullptr)
		return;
	std::string conn = tree.drm + "/card" + std::to_string(index) + "-HDMI-A-1";
	mkdir(conn.c_str(), 0755);
	WriteFile(conn + "/status", status);
}

std::string FbLink(const DrmTree& tree, const char* name) {
	std::string path = tree.root + "/fb-device";
	symlink((tree.root + "/devices/" + name).c_str(), path.c_str());
	return path;
}

void RemoveTree(const std::string& root) {
	if (root.empty())
		return;
	EXPECT_EQ(system(("rm -rf '" + root + "'").c_str()), 0);
}

}  // namespace

TEST(KMS_DRMPick, MatchingCardWins) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	MakeCard(tree, 0, "simpledrm", "connected\n");
	MakeCard(tree, 1, "amdgpu", "disconnected\n");
	std::string fb = FbLink(tree, "amdgpu");
	kanso::DRMCardChoice choice;
	ASSERT_EQ(kanso::PickDRMCard(tree.drm.c_str(), fb.c_str(), &choice), 0);
	EXPECT_STREQ(choice.path, "/dev/dri/card1");
	EXPECT_STREQ(choice.driver, "amdgpu");
	EXPECT_EQ(choice.index, 1);
	RemoveTree(tree.root);
}

TEST(KMS_DRMPick, SimpleDrmLosesWhenAnotherConnected) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	MakeCard(tree, 0, "simpledrm", "connected\n");
	MakeCard(tree, 1, "amdgpu", "connected\n");
	std::string fb = FbLink(tree, "simpledrm");
	kanso::DRMCardChoice choice;
	ASSERT_EQ(kanso::PickDRMCard(tree.drm.c_str(), fb.c_str(), &choice), 0);
	EXPECT_STREQ(choice.path, "/dev/dri/card1");
	EXPECT_STREQ(choice.driver, "amdgpu");
	RemoveTree(tree.root);
}

TEST(KMS_DRMPick, IgnoresRenderNode) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	mkdir((tree.drm + "/renderD128").c_str(), 0755);
	MakeDevice(tree, "render");
	symlink((tree.root + "/devices/render").c_str(),
		(tree.drm + "/renderD128/device").c_str());
	MakeCard(tree, 0, "simpledrm", "connected\n");
	std::string fb = FbLink(tree, "simpledrm");
	kanso::DRMCardChoice choice;
	ASSERT_EQ(kanso::PickDRMCard(tree.drm.c_str(), fb.c_str(), &choice), 0);
	EXPECT_STREQ(choice.path, "/dev/dri/card0");
	EXPECT_EQ(choice.index, 0);
	RemoveTree(tree.root);
}

TEST(KMS_DRMPick, ConnectorDirIsNotACard) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	mkdir((tree.drm + "/card0-HDMI-A-1").c_str(), 0755);
	WriteFile(tree.drm + "/card0-HDMI-A-1/status", "connected\n");
	kanso::DRMCardChoice choice;
	EXPECT_EQ(kanso::PickDRMCard(tree.drm.c_str(), nullptr, &choice), -ENOENT);
	RemoveTree(tree.root);
}

TEST(KMS_DRMPick, OnlySimpleDrmWhenAlone) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	MakeCard(tree, 0, "simpledrm", "connected\n");
	std::string fb = FbLink(tree, "simpledrm");
	kanso::DRMCardChoice choice;
	ASSERT_EQ(kanso::PickDRMCard(tree.drm.c_str(), fb.c_str(), &choice), 0);
	EXPECT_STREQ(choice.path, "/dev/dri/card0");
	EXPECT_STREQ(choice.driver, "simpledrm");
	RemoveTree(tree.root);
}

TEST(KMS_DRMPick, NoFbPrefersConnectedReal) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	MakeCard(tree, 0, "simpledrm", "connected\n");
	MakeCard(tree, 2, "bochs-drm", "connected\n");
	kanso::DRMCardChoice choice;
	ASSERT_EQ(kanso::PickDRMCard(tree.drm.c_str(),
		(tree.root + "/missing-fb").c_str(), &choice), 0);
	EXPECT_STREQ(choice.path, "/dev/dri/card2");
	EXPECT_STREQ(choice.driver, "bochs-drm");
	RemoveTree(tree.root);
}

TEST(KMS_DRMPick, EmptyDirReturnsEnoent) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	kanso::DRMCardChoice choice;
	EXPECT_EQ(kanso::PickDRMCard(tree.drm.c_str(), nullptr, &choice), -ENOENT);
	RemoveTree(tree.root);
}

TEST(KMS_DRMPick, DisconnectedDoesNotCount) {
	DrmTree tree = MakeDrmTree();
	ASSERT_FALSE(tree.root.empty());
	MakeCard(tree, 0, "amdgpu", "disconnected\n");
	kanso::DRMCardChoice choice;
	EXPECT_EQ(kanso::PickDRMCard(tree.drm.c_str(), nullptr, &choice), -ENOENT);
	RemoveTree(tree.root);
}
