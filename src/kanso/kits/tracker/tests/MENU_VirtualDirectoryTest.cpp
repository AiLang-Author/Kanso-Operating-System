#include "VirtualDirectoryEntryList.h"
#include "VirtualDirectoryManager.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <Entry.h>
#include <Path.h>
#include <StringList.h>

#include <gtest/gtest.h>


namespace {

std::string
make_temp_dir()
{
	char tmpl[] = "/tmp/kanso-menuXXXXXX";
	char* dir = mkdtemp(tmpl);
	EXPECT_NE(dir, nullptr);
	return dir != nullptr ? dir : "";
}

void
write_file(const std::string& path, const std::string& body)
{
	FILE* file = fopen(path.c_str(), "w");
	if (file == nullptr) {
		ADD_FAILURE() << path << ": " << strerror(errno);
		return;
	}
	if (!body.empty() && fputs(body.c_str(), file) < 0)
		ADD_FAILURE() << path;
	fclose(file);
}

void
mkdir_one(const std::string& path)
{
	if (mkdir(path.c_str(), 0755) != 0)
		ADD_FAILURE() << path << ": " << strerror(errno);
}

std::string
read_link(const std::string& path)
{
	char buf[PATH_MAX];
	ssize_t n = readlink(path.c_str(), buf, sizeof(buf) - 1);
	if (n < 0)
		return "";
	buf[n] = '\0';
	return buf;
}

bool
contains(const std::string& text, const std::string& needle)
{
	return text.find(needle) != std::string::npos;
}

}  // namespace


TEST(MENU_VirtualDirectory, FirstNameWins)
{
	std::string root = make_temp_dir();
	ASSERT_FALSE(root.empty());
	std::string first = root + "/first";
	std::string second = root + "/second";
	mkdir_one(first);
	mkdir_one(second);
	write_file(first + "/overlap", "first\n");
	write_file(second + "/overlap", "second\n");
	write_file(first + "/only_a", "a\n");
	write_file(second + "/only_b", "b\n");

	struct stat firstOverlap;
	ASSERT_EQ(stat((first + "/overlap").c_str(), &firstOverlap), 0);

	BStringList paths;
	ASSERT_TRUE(paths.Add(BString(first.c_str())));
	ASSERT_TRUE(paths.Add(BString(second.c_str())));

	node_ref definition(0, 0);
	BPrivate::VirtualDirectoryEntryList list(definition, paths);
	ASSERT_EQ(list.InitCheck(), B_OK);

	int overlapCount = 0;
	bool sawA = false;
	bool sawB = false;
	BEntry entry;
	while (list.GetNextEntry(&entry, false) == B_OK) {
		char name[B_FILE_NAME_LENGTH];
		ASSERT_EQ(entry.GetName(name), B_OK);
		struct stat st;
		ASSERT_EQ(entry.GetStat(&st), B_OK);
		if (strcmp(name, "overlap") == 0) {
			overlapCount++;
			EXPECT_EQ(st.st_ino, firstOverlap.st_ino);
			EXPECT_EQ(st.st_dev, firstOverlap.st_dev);
		} else if (strcmp(name, "only_a") == 0) {
			sawA = true;
		} else if (strcmp(name, "only_b") == 0) {
			sawB = true;
		} else {
			ADD_FAILURE() << name;
		}
	}

	EXPECT_EQ(overlapCount, 1);
	EXPECT_TRUE(sawA);
	EXPECT_TRUE(sawB);
}


TEST(MENU_VirtualDirectory, MenuEntriesResolveForUser)
{
	std::string home = make_temp_dir();
	ASSERT_FALSE(home.empty());
	ASSERT_EQ(setenv("HOME", home.c_str(), 1), 0);
	unsetenv("XDG_CONFIG_HOME");
	unsetenv("XDG_DATA_HOME");
	unsetenv("XDG_CACHE_HOME");
	unsetenv("XDG_STATE_HOME");

	std::ifstream input(KANSO_MENU_ENTRIES);
	ASSERT_TRUE(input.good());
	std::ostringstream body;
	body << input.rdbuf();
	body << "directory NOT_A_DIRECTORY\n";
	body << "directory /tmp/kanso-menu-absolute\n";

	std::string file = home + "/menu_entries";
	write_file(file, body.str());

	BEntry entry(file.c_str());
	entry_ref ref;
	node_ref node;
	ASSERT_EQ(entry.GetRef(&ref), B_OK);
	ASSERT_EQ(entry.GetNodeRef(&node), B_OK);

	BStringList paths;
	BPrivate::VirtualDirectoryManager* manager
		= BPrivate::VirtualDirectoryManager::Instance();
	ASSERT_NE(manager, nullptr);
	ASSERT_EQ(manager->ResolveDirectoryPaths(node, ref, paths), B_OK);

	std::vector<std::string> expected;
	expected.push_back(home + "/.config/kanso/deskbar/menu");
	expected.push_back(home
		+ "/.local/share/kanso/non-packaged/data/deskbar/menu");
	expected.push_back(home + "/.local/share/kanso/deskbar/menu");
	expected.push_back("/usr/share/kanso/non-packaged/deskbar/menu");
	expected.push_back("/usr/share/kanso/deskbar/menu");
	expected.push_back("/tmp/kanso-menu-absolute");

	ASSERT_EQ(paths.CountStrings(), static_cast<int32>(expected.size()));
	for (int32 i = 0; i < paths.CountStrings(); i++)
		EXPECT_EQ(std::string(paths.StringAt(i)), expected[static_cast<size_t>(i)]);
}


TEST(MENU_Stage, UnknownAppLandsInUtilities)
{
	std::string dest = make_temp_dir();
	ASSERT_FALSE(dest.empty());
	std::string bin = dest + "/usr/bin";
	std::string command = "mkdir -p '" + bin + "'";
	ASSERT_EQ(std::system(command.c_str()), 0);

	const char* bins[] = {
		"DeskCalc", "MysteryApp", "app_server", "kanso-fbtest",
		"DeskbarPreferences", "Clock", "Ai4", "NetworkStatus", "Deskbar", NULL
	};
	// A ported program carries a .kanso.rsrc section; the script only
	// greps for that name. A CLI tool without it never reaches the menu.
	for (int i = 0; bins[i] != NULL; i++)
		write_file(bin + "/" + bins[i], "bin .kanso.rsrc\n");
	write_file(bin + "/cli-tool", "bin\n");

	std::string errFile = dest + "/stderr";
	command = "sh '" + std::string(KANSO_DESKBAR_LINKS) + "' '" + dest
		+ "' '" + std::string(KANSO_DESKBAR_CATEGORIES) + "' 2>'" + errFile + "'";
	int status = std::system(command.c_str());
	ASSERT_NE(status, -1);
	ASSERT_TRUE(WIFEXITED(status));
	ASSERT_EQ(WEXITSTATUS(status), 0);

	std::ifstream err(errFile.c_str());
	std::ostringstream errText;
	errText << err.rdbuf();
	EXPECT_TRUE(contains(errText.str(),
		"kanso-deskbar: MysteryApp is not in the deskbar category file; adding it to Utilities"));

	std::string apps = dest + "/usr/share/kanso/apps";
	std::string prefs = dest + "/usr/share/kanso/preferences";
	std::string demos = dest + "/usr/share/kanso/demos";
	std::string menu = dest + "/usr/share/kanso/deskbar/menu";

	EXPECT_EQ(read_link(apps + "/DeskCalc"), "../../../bin/DeskCalc");
	EXPECT_EQ(read_link(menu + "/Utilities/DeskCalc"), "../../../apps/DeskCalc");
	EXPECT_EQ(read_link(menu + "/Utilities/MysteryApp"), "../../../apps/MysteryApp");
	EXPECT_EQ(read_link(menu + "/Utilities/cli-tool"), "");
	EXPECT_EQ(read_link(apps + "/cli-tool"), "");
	EXPECT_FALSE(contains(errText.str(), "cli-tool"));
	EXPECT_EQ(read_link(prefs + "/Deskbar"), "../../../bin/DeskbarPreferences");
	EXPECT_EQ(read_link(menu + "/Preferences/Deskbar"), "../../../preferences/Deskbar");
	EXPECT_EQ(read_link(menu + "/Desktop applets/NetworkStatus"),
		"../../../apps/NetworkStatus");
	EXPECT_EQ(read_link(menu + "/Desktop applets/Clock"), "../../../apps/Clock");
	EXPECT_EQ(read_link(demos + "/Ai4"), "../../../bin/Ai4");
	EXPECT_EQ(read_link(menu + "/Demos/Ai4"), "../../../demos/Ai4");

	char resolved[PATH_MAX];
	ASSERT_NE(realpath((apps + "/DeskCalc").c_str(), resolved), nullptr);
	EXPECT_EQ(std::string(resolved), bin + "/DeskCalc");
	ASSERT_NE(realpath((menu + "/Utilities/DeskCalc").c_str(), resolved), nullptr);
	EXPECT_EQ(std::string(resolved), bin + "/DeskCalc");
	ASSERT_NE(realpath((menu + "/Preferences/Deskbar").c_str(), resolved), nullptr);
	EXPECT_EQ(std::string(resolved), bin + "/DeskbarPreferences");

	EXPECT_EQ(access((apps + "/NetworkStatus").c_str(), F_OK), 0);
	EXPECT_NE(access((menu + "/System/NetworkStatus").c_str(), F_OK), 0);
	EXPECT_NE(access((apps + "/app_server").c_str(), F_OK), 0);
	EXPECT_NE(access((apps + "/kanso-fbtest").c_str(), F_OK), 0);
	EXPECT_NE(access((apps + "/Deskbar").c_str(), F_OK), 0);
	EXPECT_NE(access((menu + "/System/Deskbar").c_str(), F_OK), 0);
}
