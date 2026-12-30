#include "core/session_user.h"

#include <FindDirectory.h>

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <gtest/gtest.h>

extern "C" status_t __find_directory(directory_which which, dev_t device,
	bool createIt, char* returnedPath, int32 pathLength);

namespace {

class TempTree {
public:
	TempTree()
	{
		const char* old = getenv("KANSO_SESSION_FILE");
		hadSession = old != nullptr;
		if (hadSession)
			oldSession = old;
		char tmpl[] = "/tmp/l4pathsXXXXXX";
		char* dir = mkdtemp(tmpl);
		root = dir != nullptr ? dir : "";
		setenv("HOME", root.c_str(), 1);
		setenv("XDG_CONFIG_HOME", (root + "/config").c_str(), 1);
		setenv("XDG_DATA_HOME", (root + "/data").c_str(), 1);
		setenv("XDG_CACHE_HOME", (root + "/cache").c_str(), 1);
		setenv("XDG_STATE_HOME", (root + "/state").c_str(), 1);
		setenv("KANSO_SESSION_FILE", (root + "/no-session").c_str(), 1);
		kanso::TestingReloadSessionUser();
		mkdir((root + "/config").c_str(), 0755);
		mkdir((root + "/data").c_str(), 0755);
		mkdir((root + "/cache").c_str(), 0755);
		mkdir((root + "/state").c_str(), 0755);
	}

	~TempTree()
	{
		if (hadSession)
			setenv("KANSO_SESSION_FILE", oldSession.c_str(), 1);
		else
			unsetenv("KANSO_SESSION_FILE");
		kanso::TestingReloadSessionUser();
	}

	std::string root;
	std::string oldSession;
	bool hadSession = false;
};

std::string
lookup(directory_which which, bool create = false)
{
	char buf[B_PATH_NAME_LENGTH];
	status_t status = find_directory(which, static_cast<dev_t>(-1), create, buf,
		static_cast<int32>(sizeof(buf)));
	EXPECT_EQ(status, B_OK) << which;
	return status == B_OK ? std::string(buf) : std::string();
}

}  // namespace

TEST(L4Paths, XdgAndSystemDirectories)
{
	TempTree tree;
	EXPECT_EQ(lookup(B_USER_DIRECTORY), tree.root);
	EXPECT_EQ(lookup(B_USER_SETTINGS_DIRECTORY), tree.root + "/config/kanso");
	EXPECT_EQ(lookup(B_USER_CONFIG_DIRECTORY), tree.root + "/config/kanso");
	EXPECT_EQ(lookup(B_USER_DATA_DIRECTORY), tree.root + "/data/kanso");
	EXPECT_EQ(lookup(B_USER_CACHE_DIRECTORY), tree.root + "/cache/kanso");
	EXPECT_EQ(lookup(B_USER_LOG_DIRECTORY), tree.root + "/state/kanso/log");
	EXPECT_EQ(lookup(B_TRASH_DIRECTORY), tree.root + "/data/Trash");
	EXPECT_EQ(lookup(B_DESKTOP_DIRECTORY), tree.root + "/Desktop");
	EXPECT_EQ(lookup(B_SYSTEM_DIRECTORY), "/usr/lib/kanso");
	EXPECT_EQ(lookup(B_SYSTEM_LIB_DIRECTORY), "/usr/lib/kanso");
	EXPECT_EQ(lookup(B_SYSTEM_ADDONS_DIRECTORY), "/usr/lib/kanso/add-ons");
	EXPECT_EQ(lookup(B_SYSTEM_DATA_DIRECTORY), "/usr/share/kanso");
	EXPECT_EQ(lookup(B_SYSTEM_SETTINGS_DIRECTORY), "/etc/kanso");
	EXPECT_EQ(lookup(B_SYSTEM_TEMP_DIRECTORY), "/tmp");
	EXPECT_EQ(lookup(B_APPS_DIRECTORY), "/usr/share/kanso/apps");
	EXPECT_EQ(lookup(B_USER_NONPACKAGED_DATA_DIRECTORY),
		tree.root + "/data/kanso/non-packaged/data");

	std::string dirs = tree.root + "/config/user-dirs.dirs";
	FILE* file = fopen(dirs.c_str(), "w");
	ASSERT_NE(file, nullptr);
	fputs("XDG_DESKTOP_DIR=\"$HOME/MyDesk\"\n", file);
	fclose(file);
	EXPECT_EQ(lookup(B_DESKTOP_DIRECTORY), tree.root + "/MyDesk");

	char buf[B_PATH_NAME_LENGTH];
	memset(buf, 'X', sizeof(buf));
	EXPECT_EQ(find_directory(B_SYSTEM_DIRECTORY, static_cast<dev_t>(-1), false,
		buf, 4), B_BUFFER_OVERFLOW);
	EXPECT_EQ(buf[0], 'X');
	EXPECT_EQ(find_directory(B_SYSTEM_DIRECTORY, 0, false, nullptr, 8),
		B_BAD_VALUE);
	EXPECT_EQ(find_directory(static_cast<directory_which>(99999),
		static_cast<dev_t>(2), false, buf, 32), B_BAD_VALUE);

	struct stat st;
	ASSERT_EQ(stat("/", &st), 0);
	dev_t other = st.st_dev + 1;
	if (other == 0)
		other = 2;
	EXPECT_EQ(find_directory(B_SYSTEM_DIRECTORY, other, false, buf,
		static_cast<int32>(sizeof(buf))), B_NOT_SUPPORTED);

	char via_private[B_PATH_NAME_LENGTH];
	ASSERT_EQ(__find_directory(B_USER_DIRECTORY, static_cast<dev_t>(-1), false,
		via_private, static_cast<int32>(sizeof(via_private))), B_OK);
	EXPECT_STREQ(via_private, tree.root.c_str());

	EXPECT_EQ(find_directory(B_USER_SETTINGS_DIRECTORY, static_cast<dev_t>(-1),
		true, buf, static_cast<int32>(sizeof(buf))), B_OK);
	ASSERT_EQ(stat(buf, &st), 0);
	EXPECT_TRUE(S_ISDIR(st.st_mode));
}

TEST(L4Paths, FontDirectories)
{
	TempTree tree;
	EXPECT_EQ(lookup(B_SYSTEM_FONTS_DIRECTORY), "/usr/share/kanso/fonts");
	EXPECT_EQ(lookup(B_BEOS_FONTS_DIRECTORY), "/usr/share/kanso/fonts");
	EXPECT_EQ(lookup(B_SYSTEM_NONPACKAGED_FONTS_DIRECTORY),
		"/usr/share/kanso/non-packaged/fonts");
	EXPECT_EQ(lookup(B_USER_FONTS_DIRECTORY), tree.root + "/data/kanso/fonts");
	EXPECT_EQ(lookup(B_USER_NONPACKAGED_FONTS_DIRECTORY),
		tree.root + "/data/kanso/non-packaged/fonts");
}

TEST(L4Paths, FindPathsAndFindPathForPath)
{
	TempTree tree;
	char** paths = nullptr;
	size_t count = 0;
	ASSERT_EQ(find_paths(B_FIND_PATH_SETTINGS_DIRECTORY, nullptr, &paths, &count),
		B_OK);
	ASSERT_EQ(count, 4u);
	EXPECT_EQ(std::string(paths[0]), tree.root + "/config/kanso/non-packaged");
	EXPECT_EQ(std::string(paths[1]), tree.root + "/config/kanso");
	EXPECT_STREQ(paths[2], "/etc/kanso/non-packaged");
	EXPECT_STREQ(paths[3], "/etc/kanso");
	free(paths);

	ASSERT_EQ(find_paths_etc(nullptr, B_FIND_PATH_SETTINGS_DIRECTORY, nullptr,
		B_FIND_PATHS_USER_ONLY, &paths, &count), B_OK);
	ASSERT_EQ(count, 2u);
	free(paths);

	ASSERT_EQ(find_paths_etc("arm", B_FIND_PATH_MEDIA_NODES_DIRECTORY, nullptr,
		B_FIND_PATHS_SYSTEM_ONLY, &paths, &count), B_OK);
	ASSERT_EQ(count, 2u);
	EXPECT_EQ(std::string(paths[0]),
		"/usr/lib/kanso/non-packaged/add-ons/arm/media");
	EXPECT_EQ(std::string(paths[1]), "/usr/share/kanso/add-ons/arm/media");
	free(paths);

	ASSERT_EQ(find_paths_etc("x86_64", B_FIND_PATH_LIB_DIRECTORY, nullptr,
		B_FIND_PATHS_SYSTEM_ONLY, &paths, &count), B_OK);
	ASSERT_EQ(count, 2u);
	EXPECT_STREQ(paths[0], "/usr/lib/kanso/non-packaged/lib");
	EXPECT_STREQ(paths[1], "/usr/lib/kanso");
	free(paths);

	EXPECT_EQ(find_paths(B_FIND_PATH_IMAGE_PATH, nullptr, &paths, &count),
		B_BAD_VALUE);
	EXPECT_EQ(find_paths(B_FIND_PATH_PACKAGE_PATH, nullptr, &paths, &count),
		B_BAD_VALUE);
	EXPECT_EQ(find_paths(B_FIND_PATH_SETTINGS_DIRECTORY, nullptr, nullptr, &count),
		B_BAD_VALUE);

	char buf[B_PATH_NAME_LENGTH];
	ASSERT_EQ(find_path_for_path("/usr/lib/kanso/libfoo.so",
		B_FIND_PATH_ADD_ONS_DIRECTORY, "media", buf, sizeof(buf)), B_OK);
	EXPECT_STREQ(buf, "/usr/lib/kanso/add-ons/media");

	std::string tool = tree.root + "/data/kanso/non-packaged/bin/tool";
	ASSERT_EQ(find_path_for_path(tool.c_str(), B_FIND_PATH_LIB_DIRECTORY, nullptr,
		buf, sizeof(buf)), B_OK);
	EXPECT_EQ(std::string(buf), tree.root + "/data/kanso/non-packaged/lib");

	EXPECT_EQ(find_path_for_path("/usr/lib/kanso/a.so", B_FIND_PATH_IMAGE_PATH,
		nullptr, buf, sizeof(buf)), B_BAD_VALUE);
	EXPECT_EQ(find_path_for_path_etc("/usr/lib/kanso/a.so", "some_package",
		nullptr, B_FIND_PATH_LIB_DIRECTORY, nullptr, 0, buf, sizeof(buf)),
		B_NOT_SUPPORTED);
	EXPECT_EQ(find_path_for_path("/not/an/install/root/a.so",
		B_FIND_PATH_LIB_DIRECTORY, nullptr, buf, sizeof(buf)),
		B_ENTRY_NOT_FOUND);

	memset(buf, 'Y', 8);
	EXPECT_EQ(find_path_for_path("/usr/lib/kanso/a.so", B_FIND_PATH_BIN_DIRECTORY,
		nullptr, buf, 4), B_BUFFER_OVERFLOW);
	EXPECT_EQ(buf[0], 'Y');

	ASSERT_EQ(find_paths_etc(nullptr, B_FIND_PATH_ADD_ONS_DIRECTORY, "extra",
		B_FIND_PATHS_USER_ONLY | B_FIND_PATH_CREATE_DIRECTORY, &paths, &count),
		B_OK);
	ASSERT_EQ(count, 2u);
	struct stat st;
	EXPECT_EQ(stat(paths[0], &st), 0);
	EXPECT_TRUE(S_ISDIR(st.st_mode));
	EXPECT_EQ(stat(paths[1], &st), 0);
	free(paths);

	EXPECT_EQ(find_path_for_path_etc("/usr/lib/kanso/a.so", nullptr, nullptr,
		B_FIND_PATH_ADD_ONS_DIRECTORY, "no-such-leaf",
		B_FIND_PATH_EXISTING_ONLY, buf, sizeof(buf)), B_ENTRY_NOT_FOUND);
}

TEST(L4Paths, SessionFileRedirectsDocuments)
{
	TempTree tree;
	std::string file = tree.root + "/session-user";
	FILE* out = fopen(file.c_str(), "w");
	ASSERT_NE(out, nullptr);
	fputs("pathprobe\n", out);
	fclose(out);
	setenv("KANSO_SESSION_FILE", file.c_str(), 1);
	kanso::TestingReloadSessionUser();

	EXPECT_EQ(lookup(B_USER_DIRECTORY), "/users/pathprobe");
	EXPECT_EQ(lookup(B_DESKTOP_DIRECTORY), "/users/pathprobe/Desktop");
	EXPECT_EQ(lookup(B_USER_SETTINGS_DIRECTORY),
		"/users/pathprobe/.config/kanso");
	EXPECT_EQ(lookup(B_USER_CONFIG_DIRECTORY),
		"/users/pathprobe/.config/kanso");
	EXPECT_EQ(lookup(B_USER_CACHE_DIRECTORY), tree.root + "/cache/kanso");
	EXPECT_EQ(lookup(B_TRASH_DIRECTORY), tree.root + "/data/Trash");
	EXPECT_EQ(lookup(B_USER_FONTS_DIRECTORY), tree.root + "/data/kanso/fonts");

	std::string dirs = tree.root + "/config/user-dirs.dirs";
	FILE* desk = fopen(dirs.c_str(), "w");
	ASSERT_NE(desk, nullptr);
	fputs("XDG_DESKTOP_DIR=\"$HOME/MyDesk\"\n", desk);
	fclose(desk);
	EXPECT_EQ(lookup(B_DESKTOP_DIRECTORY), "/users/pathprobe/Desktop");

	struct stat before;
	bool usersExisted = stat("/users", &before) == 0;
	char buf[B_PATH_NAME_LENGTH];
	EXPECT_EQ(find_directory(B_USER_DIRECTORY, static_cast<dev_t>(-1), true, buf,
		static_cast<int32>(sizeof(buf))), B_OK);
	EXPECT_EQ(find_directory(B_DESKTOP_DIRECTORY, static_cast<dev_t>(-1), true, buf,
		static_cast<int32>(sizeof(buf))), B_OK);
	struct stat st;
	EXPECT_NE(stat("/users/pathprobe", &st), 0);
	EXPECT_NE(stat("/users/pathprobe/Desktop", &st), 0);
	if (!usersExisted) {
		EXPECT_NE(stat("/users", &st), 0);
	}

	out = fopen(file.c_str(), "w");
	ASSERT_NE(out, nullptr);
	fputs("1bad\n", out);
	fclose(out);
	kanso::TestingReloadSessionUser();
	EXPECT_EQ(lookup(B_USER_DIRECTORY), tree.root);
	EXPECT_EQ(lookup(B_DESKTOP_DIRECTORY), tree.root + "/MyDesk");

	out = fopen(file.c_str(), "w");
	ASSERT_NE(out, nullptr);
	fputs("user guest\n", out);
	fclose(out);
	kanso::TestingReloadSessionUser();
	EXPECT_EQ(lookup(B_USER_DIRECTORY), tree.root);
}
