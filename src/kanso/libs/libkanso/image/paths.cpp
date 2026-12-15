#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "core/session_user.h"

#include <FindDirectory.h>
#include <image.h>

#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>

/* Non-boot volumes: Linux has one path namespace here. dev_t is unsigned, so
 * 0 and (dev_t)-1 (the C++ find_directory default) mean the boot volume, as
 * does st_dev of "/". Any other dev_t returns B_NOT_SUPPORTED. Per-volume
 * Desktop and Trash are not implemented.
 *
 * B_SYSTEM_DIRECTORY is /usr/lib/kanso. It is not a parent of /usr/share/kanso
 * or /etc/kanso; do not concatenate those onto it.
 * Primary architecture is x86_64. A different architecture string inserts
 * /<arch> at the '%' in a path pattern.
 */

namespace {

constexpr const char* kArch = "x86_64";
constexpr const char* kSysLib = "/usr/lib/kanso";
constexpr const char* kSysShare = "/usr/share/kanso";
constexpr const char* kSysEtc = "/etc/kanso";
constexpr const char* kSysVar = "/var/lib/kanso";
constexpr const char* kSysCache = "/var/cache/kanso";
constexpr const char* kSysLog = "/var/log/kanso";
constexpr const char* kSysSpool = "/var/spool/kanso";
constexpr const char* kSysTmp = "/tmp";

static_assert(B_DESKTOP_DIRECTORY == 0, "desktop");
static_assert(B_TRASH_DIRECTORY == 1, "trash");
static_assert(B_SYSTEM_DIRECTORY == 1000, "system");
static_assert(B_BEOS_DIRECTORY == B_SYSTEM_DIRECTORY, "beos alias");
static_assert(B_BEOS_SYSTEM_DIRECTORY == 1001, "beos system");
static_assert(B_SYSTEM_ADDONS_DIRECTORY == 1002, "addons");
static_assert(B_BEOS_ADDONS_DIRECTORY == B_SYSTEM_ADDONS_DIRECTORY, "beos addons");
static_assert(B_BEOS_FONTS_DIRECTORY == B_SYSTEM_FONTS_DIRECTORY, "beos fonts");
static_assert(B_BEOS_ETC_DIRECTORY == 1009, "beos etc");
static_assert(B_SYSTEM_DOCUMENTATION_DIRECTORY == 1010, "docs");
static_assert(B_SYSTEM_DESKBAR_DIRECTORY == 1019, "deskbar");
static_assert(B_SYSTEM_ETC_DIRECTORY == 2008, "etc");
static_assert(B_SYSTEM_SETTINGS_DIRECTORY == 2010, "settings");
static_assert(B_SYSTEM_LOG_DIRECTORY == 2012, "log");
static_assert(B_SYSTEM_CACHE_DIRECTORY == 2020, "cache");
static_assert(B_SYSTEM_NONPACKAGED_DIRECTORY == 2023, "np");
static_assert(B_SYSTEM_NONPACKAGED_DEVELOP_DIRECTORY == 2034, "np develop");
static_assert(B_USER_DIRECTORY == 3000, "user");
static_assert(B_USER_VAR_DIRECTORY == 3037, "user var");
static_assert(B_APPS_DIRECTORY == 4000, "apps");
static_assert(B_PREFERENCES_DIRECTORY == 4001, "prefs");
static_assert(B_UTILITIES_DIRECTORY == 4002, "utilities");
static_assert(B_PACKAGE_LINKS_DIRECTORY == 4003, "links");

status_t
posix_error()
{
	return B_FROM_POSIX_ERROR(errno);
}

std::string
home_dir()
{
	const char* home = getenv("HOME");
	if (home != nullptr && home[0] == '/')
		return home;
	struct passwd pwd;
	struct passwd* result = nullptr;
	char buf[8192];
	if (getpwuid_r(geteuid(), &pwd, buf, sizeof(buf), &result) == 0
		&& result != nullptr && result->pw_dir != nullptr
		&& result->pw_dir[0] == '/') {
		return result->pw_dir;
	}
	return {};
}

std::string
xdg_dir(const char* env, const char* fallback)
{
	const char* value = getenv(env);
	if (value != nullptr && value[0] == '/')
		return value;
	std::string home = home_dir();
	if (home.empty())
		return {};
	return home + fallback;
}

std::string
expand_home(const std::string& value)
{
	std::string home = home_dir();
	std::string out;
	for (size_t i = 0; i < value.size();) {
		if (value.compare(i, 5, "$HOME") == 0
			&& (i + 5 == value.size() || value[i + 5] == '/')) {
			out += home;
			i += 5;
		} else {
			out.push_back(value[i]);
			i++;
		}
	}
	return out;
}

std::string
unquote(const char* text)
{
	while (*text == ' ' || *text == '\t')
		text++;
	if (*text == '"' || *text == '\'') {
		char quote = *text++;
		std::string value;
		while (*text != '\0' && *text != quote && *text != '\n')
			value.push_back(*text++);
		return value;
	}
	std::string value;
	while (*text != '\0' && *text != '\n' && *text != '\r')
		value.push_back(*text++);
	while (!value.empty()
		&& (value.back() == ' ' || value.back() == '\t')) {
		value.pop_back();
	}
	return value;
}

std::string
desktop_dir(const std::string& config_home)
{
	if (!config_home.empty()) {
		std::string file = config_home + "/user-dirs.dirs";
		FILE* handle = fopen(file.c_str(), "r");
		if (handle != nullptr) {
			char line[1024];
			while (fgets(line, sizeof(line), handle) != nullptr) {
				if (strncmp(line, "XDG_DESKTOP_DIR=", 16) != 0)
					continue;
				std::string value = expand_home(unquote(line + 16));
				fclose(handle);
				if (!value.empty() && value[0] == '/')
					return value;
				break;
			}
			fclose(handle);
		}
	}
	std::string home = home_dir();
	if (home.empty())
		return {};
	return home + "/Desktop";
}

struct Roots {
	std::string home;
	std::string data;
	std::string data_np;
	std::string config;
	std::string config_np;
	std::string cache;
	std::string cache_np;
	std::string state;
	std::string state_np;
	std::string desktop;
	std::string trash;
	std::string data_home;
};

Roots
roots()
{
	Roots r;
	r.home = home_dir();
	std::string data_home = xdg_dir("XDG_DATA_HOME", "/.local/share");
	std::string config_home = xdg_dir("XDG_CONFIG_HOME", "/.config");
	std::string cache_home = xdg_dir("XDG_CACHE_HOME", "/.cache");
	std::string state_home = xdg_dir("XDG_STATE_HOME", "/.local/state");
	r.data_home = data_home;
	if (!data_home.empty()) {
		r.data = data_home + "/kanso";
		r.data_np = r.data + "/non-packaged";
		r.trash = data_home + "/Trash";
	}
	if (!config_home.empty()) {
		r.config = config_home + "/kanso";
		r.config_np = r.config + "/non-packaged";
	}
	if (!cache_home.empty()) {
		r.cache = cache_home + "/kanso";
		r.cache_np = r.cache + "/non-packaged";
	}
	if (!state_home.empty()) {
		r.state = state_home + "/kanso";
		r.state_np = r.state + "/non-packaged";
	}
	std::string session = kanso::SessionUserName();
	if (!session.empty()) {
		r.home = "/users/" + session;
		r.desktop = r.home + "/Desktop";
		// FileTypes and the registrar both read this. A process whose
		// HOME is still a rootfs path must write the same user database,
		// under the session home, so a choice survives the next login.
		r.config = r.home + "/.config/kanso";
		r.config_np = r.config + "/non-packaged";
	} else {
		r.desktop = desktop_dir(config_home);
	}
	return r;
}

// The file socket owns these trees. A kernel directory at the same path
// is a different store.
bool
filetree_path(const std::string& path)
{
	auto under = [&](const char* prefix) {
		size_t n = strlen(prefix);
		if (path.size() < n || path.compare(0, n, prefix) != 0)
			return false;
		return path.size() == n || path[n] == '/';
	};
	return under("/users") || under("/shared") || under("/sandboxes");
}

std::string
np(const char* root)
{
	return std::string(root) + "/non-packaged";
}

bool
boot_volume(dev_t volume)
{
	/* 0 and (dev_t)-1 are the default. dev_t matches glibc st_dev. */
	if (volume == 0 || volume == static_cast<dev_t>(-1))
		return true;
	struct stat st;
	if (stat("/", &st) == 0 && volume == st.st_dev)
		return true;
	return false;
}

status_t
mkdir_p(const std::string& path)
{
	if (path.empty() || path[0] != '/')
		return B_BAD_VALUE;
	for (size_t i = 1; i <= path.size(); i++) {
		if (i != path.size() && path[i] != '/')
			continue;
		std::string cur = path.substr(0, i);
		if (cur.empty() || cur == "/")
			continue;
		if (mkdir(cur.c_str(), 0755) == 0)
			continue;
		if (errno != EEXIST)
			return posix_error();
		struct stat st;
		if (stat(cur.c_str(), &st) != 0)
			return posix_error();
		if (!S_ISDIR(st.st_mode))
			return B_NOT_A_DIRECTORY;
	}
	return B_OK;
}

status_t
resolve_which(directory_which which, std::string& out)
{
	Roots r = roots();
	switch (static_cast<int>(which)) {
		case B_DESKTOP_DIRECTORY:
			if (r.desktop.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.desktop;
			return B_OK;
		case B_TRASH_DIRECTORY:
			if (r.trash.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.trash;
			return B_OK;

		case B_SYSTEM_DIRECTORY:
		case B_BEOS_SYSTEM_DIRECTORY:
		case B_SYSTEM_LIB_DIRECTORY:
			out = kSysLib;
			return B_OK;
		case B_SYSTEM_ADDONS_DIRECTORY:
			out = std::string(kSysLib) + "/add-ons";
			return B_OK;
		case B_SYSTEM_BOOT_DIRECTORY:
			out = std::string(kSysLib) + "/boot";
			return B_OK;
		case B_SYSTEM_SERVERS_DIRECTORY:
			out = std::string(kSysLib) + "/servers";
			return B_OK;
		case B_SYSTEM_BIN_DIRECTORY:
			out = std::string(kSysLib) + "/bin";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_DIRECTORY:
			out = np(kSysLib);
			return B_OK;
		case B_SYSTEM_NONPACKAGED_ADDONS_DIRECTORY:
			out = np(kSysLib) + "/add-ons";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_TRANSLATORS_DIRECTORY:
			out = np(kSysLib) + "/add-ons/Translators";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_MEDIA_NODES_DIRECTORY:
			out = np(kSysLib) + "/add-ons/media";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_BIN_DIRECTORY:
			out = np(kSysLib) + "/bin";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_LIB_DIRECTORY:
			out = np(kSysLib) + "/lib";
			return B_OK;
		case B_PACKAGE_LINKS_DIRECTORY:
			out = std::string(kSysLib) + "/package-links";
			return B_OK;

		// B_BEOS_FONTS_DIRECTORY is the same value, so this is the BeOS
		// fonts directory too. Kanso stores both at system/data/fonts.
		case B_SYSTEM_FONTS_DIRECTORY:
			out = std::string(kSysShare) + "/fonts";
			return B_OK;
		case B_SYSTEM_DATA_DIRECTORY:
			out = kSysShare;
			return B_OK;
		case B_SYSTEM_SOUNDS_DIRECTORY:
			out = std::string(kSysShare) + "/sounds";
			return B_OK;
		case B_SYSTEM_DOCUMENTATION_DIRECTORY:
			out = std::string(kSysShare) + "/documentation";
			return B_OK;
		case B_SYSTEM_APPS_DIRECTORY:
		case B_APPS_DIRECTORY:
		case B_UTILITIES_DIRECTORY:
			out = std::string(kSysShare) + "/apps";
			return B_OK;
		case B_SYSTEM_PREFERENCES_DIRECTORY:
		case B_PREFERENCES_DIRECTORY:
			out = std::string(kSysShare) + "/preferences";
			return B_OK;
		case B_SYSTEM_DEVELOP_DIRECTORY:
			out = std::string(kSysShare) + "/develop";
			return B_OK;
		case B_SYSTEM_HEADERS_DIRECTORY:
			out = std::string(kSysShare) + "/develop/headers";
			return B_OK;
		case B_SYSTEM_DESKBAR_DIRECTORY:
			out = std::string(kSysShare) + "/deskbar/menu";
			return B_OK;
		case B_SYSTEM_PACKAGES_DIRECTORY:
			out = std::string(kSysShare) + "/packages";
			return B_OK;
		case B_SYSTEM_TRANSLATORS_DIRECTORY:
			out = std::string(kSysShare) + "/add-ons/Translators";
			return B_OK;
		case B_SYSTEM_MEDIA_NODES_DIRECTORY:
			out = std::string(kSysShare) + "/add-ons/media";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_DATA_DIRECTORY:
			out = np(kSysShare);
			return B_OK;
		case B_SYSTEM_NONPACKAGED_FONTS_DIRECTORY:
			out = np(kSysShare) + "/fonts";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_SOUNDS_DIRECTORY:
			out = np(kSysShare) + "/sounds";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_DOCUMENTATION_DIRECTORY:
			out = np(kSysShare) + "/documentation";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_HEADERS_DIRECTORY:
			out = np(kSysShare) + "/develop/headers";
			return B_OK;
		case B_SYSTEM_NONPACKAGED_DEVELOP_DIRECTORY:
			out = np(kSysShare) + "/develop";
			return B_OK;

		case B_BEOS_ETC_DIRECTORY:
		case B_SYSTEM_ETC_DIRECTORY:
		case B_SYSTEM_SETTINGS_DIRECTORY:
			out = kSysEtc;
			return B_OK;
		case B_SYSTEM_LOG_DIRECTORY:
			out = kSysLog;
			return B_OK;
		case B_SYSTEM_SPOOL_DIRECTORY:
			out = kSysSpool;
			return B_OK;
		case B_SYSTEM_TEMP_DIRECTORY:
			out = kSysTmp;
			return B_OK;
		case B_SYSTEM_VAR_DIRECTORY:
			out = kSysVar;
			return B_OK;
		case B_SYSTEM_CACHE_DIRECTORY:
			out = kSysCache;
			return B_OK;

		case B_USER_DIRECTORY:
			if (r.home.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.home;
			return B_OK;
		case B_USER_CONFIG_DIRECTORY:
		case B_USER_SETTINGS_DIRECTORY:
			if (r.config.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.config;
			return B_OK;
		case B_USER_ETC_DIRECTORY:
			if (r.config.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.config + "/etc";
			return B_OK;
		case B_USER_DESKBAR_DIRECTORY:
			if (r.config.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.config + "/deskbar/menu";
			return B_OK;
		case B_USER_PRINTERS_DIRECTORY:
			if (r.config.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.config + "/printers";
			return B_OK;
		case B_USER_BOOT_DIRECTORY:
			if (r.config.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.config + "/boot";
			return B_OK;
		case B_USER_CACHE_DIRECTORY:
			if (r.cache.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.cache;
			return B_OK;
		case B_USER_LOG_DIRECTORY:
			if (r.state.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.state + "/log";
			return B_OK;
		case B_USER_SPOOL_DIRECTORY:
			if (r.state.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.state + "/spool";
			return B_OK;
		case B_USER_VAR_DIRECTORY:
			if (r.state.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.state;
			return B_OK;

		case B_USER_DATA_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data;
			return B_OK;
		case B_USER_ADDONS_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/add-ons";
			return B_OK;
		case B_USER_FONTS_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/fonts";
			return B_OK;
		case B_USER_LIB_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/lib";
			return B_OK;
		case B_USER_SOUNDS_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/sounds";
			return B_OK;
		case B_USER_PACKAGES_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/packages";
			return B_OK;
		case B_USER_DEVELOP_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/develop";
			return B_OK;
		case B_USER_HEADERS_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/develop/headers";
			return B_OK;
		case B_USER_DOCUMENTATION_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/documentation";
			return B_OK;
		case B_USER_SERVERS_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/servers";
			return B_OK;
		case B_USER_APPS_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/apps";
			return B_OK;
		case B_USER_BIN_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/bin";
			return B_OK;
		case B_USER_PREFERENCES_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/preferences";
			return B_OK;
		case B_USER_TRANSLATORS_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/add-ons/Translators";
			return B_OK;
		case B_USER_MEDIA_NODES_DIRECTORY:
			if (r.data.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data + "/add-ons/media";
			return B_OK;

		case B_USER_NONPACKAGED_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np;
			return B_OK;
		case B_USER_NONPACKAGED_ADDONS_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/add-ons";
			return B_OK;
		case B_USER_NONPACKAGED_TRANSLATORS_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/add-ons/Translators";
			return B_OK;
		case B_USER_NONPACKAGED_MEDIA_NODES_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/add-ons/media";
			return B_OK;
		case B_USER_NONPACKAGED_BIN_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/bin";
			return B_OK;
		case B_USER_NONPACKAGED_DATA_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/data";
			return B_OK;
		case B_USER_NONPACKAGED_FONTS_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/fonts";
			return B_OK;
		case B_USER_NONPACKAGED_SOUNDS_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/sounds";
			return B_OK;
		case B_USER_NONPACKAGED_DOCUMENTATION_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/documentation";
			return B_OK;
		case B_USER_NONPACKAGED_LIB_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/lib";
			return B_OK;
		case B_USER_NONPACKAGED_HEADERS_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/develop/headers";
			return B_OK;
		case B_USER_NONPACKAGED_DEVELOP_DIRECTORY:
			if (r.data_np.empty())
				return B_ENTRY_NOT_FOUND;
			out = r.data_np + "/develop";
			return B_OK;
		default:
			return B_BAD_VALUE;
	}
}

const char*
arch_or_null(const char* architecture)
{
	if (architecture == nullptr || architecture[0] == '\0'
		|| strcmp(architecture, kArch) == 0) {
		return nullptr;
	}
	return architecture;
}

std::string
apply_arch(const std::string& root, const char* rel, const char* architecture)
{
	std::string out = root;
	bool secondary = architecture != nullptr;
	if (rel == nullptr)
		return out;
	for (const char* p = rel; *p != '\0'; p++) {
		if (*p == '%') {
			if (secondary) {
				out.push_back('/');
				out += architecture;
			}
		} else {
			out.push_back(*p);
		}
	}
	return out;
}

enum SlotRoot {
	R_DataNp,
	R_Data,
	R_ConfigNp,
	R_Config,
	R_CacheNp,
	R_Cache,
	R_StateNp,
	R_State,
	R_SysLib,
	R_SysLibNp,
	R_SysShare,
	R_SysShareNp,
	R_SysEtc,
	R_SysEtcNp,
	R_SysVar,
	R_SysVarNp,
	R_SysCache,
	R_SysCacheNp,
	R_SysLog,
	R_SysLogNp,
	R_SysSpool,
	R_SysSpoolNp
};

bool
slot_root(const Roots& r, SlotRoot root, std::string& out)
{
	switch (root) {
		case R_DataNp: out = r.data_np; break;
		case R_Data: out = r.data; break;
		case R_ConfigNp: out = r.config_np; break;
		case R_Config: out = r.config; break;
		case R_CacheNp: out = r.cache_np; break;
		case R_Cache: out = r.cache; break;
		case R_StateNp: out = r.state_np; break;
		case R_State: out = r.state; break;
		case R_SysLib: out = kSysLib; break;
		case R_SysLibNp: out = np(kSysLib); break;
		case R_SysShare: out = kSysShare; break;
		case R_SysShareNp: out = np(kSysShare); break;
		case R_SysEtc: out = kSysEtc; break;
		case R_SysEtcNp: out = np(kSysEtc); break;
		case R_SysVar: out = kSysVar; break;
		case R_SysVarNp: out = np(kSysVar); break;
		case R_SysCache: out = kSysCache; break;
		case R_SysCacheNp: out = np(kSysCache); break;
		case R_SysLog: out = kSysLog; break;
		case R_SysLogNp: out = np(kSysLog); break;
		case R_SysSpool: out = kSysSpool; break;
		case R_SysSpoolNp: out = np(kSysSpool); break;
	}
	return !out.empty();
}

struct Slot {
	SlotRoot root;
	const char* rel;
	Slot() : root(R_Data), rel("") {}
	Slot(SlotRoot root_, const char* rel_) : root(root_), rel(rel_) {}
};

/* Four installation slots: user non-packaged, user, system non-packaged, system.
 * '%' is where a secondary architecture directory is inserted.
 */
bool
slots_for(path_base_directory base, Slot out[4])
{
	switch (base) {
		case B_FIND_PATH_INSTALLATION_LOCATION_DIRECTORY:
			out[0] = {R_DataNp, ""};
			out[1] = {R_Data, ""};
			out[2] = {R_SysLibNp, ""};
			out[3] = {R_SysLib, ""};
			return true;
		case B_FIND_PATH_ADD_ONS_DIRECTORY:
			out[0] = {R_DataNp, "/add-ons%"};
			out[1] = {R_Data, "/add-ons%"};
			out[2] = {R_SysLibNp, "/add-ons%"};
			out[3] = {R_SysLib, "/add-ons%"};
			return true;
		case B_FIND_PATH_APPS_DIRECTORY:
			out[0] = {R_DataNp, "/apps"};
			out[1] = {R_Data, "/apps"};
			out[2] = {R_SysShareNp, "/apps"};
			out[3] = {R_SysShare, "/apps"};
			return true;
		case B_FIND_PATH_BIN_DIRECTORY:
			out[0] = {R_DataNp, "/bin%"};
			out[1] = {R_Data, "/bin%"};
			out[2] = {R_SysLibNp, "/bin%"};
			out[3] = {R_SysLib, "/bin%"};
			return true;
		case B_FIND_PATH_BOOT_DIRECTORY:
			out[0] = {R_ConfigNp, "/boot"};
			out[1] = {R_Config, "/boot"};
			out[2] = {R_SysLibNp, "/boot"};
			out[3] = {R_SysLib, "/boot"};
			return true;
		case B_FIND_PATH_CACHE_DIRECTORY:
			out[0] = {R_CacheNp, ""};
			out[1] = {R_Cache, ""};
			out[2] = {R_SysCacheNp, ""};
			out[3] = {R_SysCache, ""};
			return true;
		case B_FIND_PATH_DATA_DIRECTORY:
			out[0] = {R_DataNp, "/data"};
			out[1] = {R_Data, ""};
			out[2] = {R_SysShareNp, ""};
			out[3] = {R_SysShare, ""};
			return true;
		case B_FIND_PATH_DEVELOP_DIRECTORY:
			out[0] = {R_DataNp, "/develop"};
			out[1] = {R_Data, "/develop"};
			out[2] = {R_SysShareNp, "/develop"};
			out[3] = {R_SysShare, "/develop"};
			return true;
		case B_FIND_PATH_DEVELOP_LIB_DIRECTORY:
			out[0] = {R_DataNp, "/develop/lib%"};
			out[1] = {R_Data, "/develop/lib%"};
			out[2] = {R_SysShareNp, "/develop/lib%"};
			out[3] = {R_SysShare, "/develop/lib%"};
			return true;
		case B_FIND_PATH_DOCUMENTATION_DIRECTORY:
			out[0] = {R_DataNp, "/documentation"};
			out[1] = {R_Data, "/documentation"};
			out[2] = {R_SysShareNp, "/documentation"};
			out[3] = {R_SysShare, "/documentation"};
			return true;
		case B_FIND_PATH_ETC_DIRECTORY:
			out[0] = {R_ConfigNp, "/etc"};
			out[1] = {R_Config, "/etc"};
			out[2] = {R_SysEtcNp, ""};
			out[3] = {R_SysEtc, ""};
			return true;
		case B_FIND_PATH_FONTS_DIRECTORY:
			out[0] = {R_DataNp, "/fonts"};
			out[1] = {R_Data, "/fonts"};
			out[2] = {R_SysShareNp, "/fonts"};
			out[3] = {R_SysShare, "/fonts"};
			return true;
		case B_FIND_PATH_HEADERS_DIRECTORY:
			out[0] = {R_DataNp, "/develop/headers%"};
			out[1] = {R_Data, "/develop/headers%"};
			out[2] = {R_SysShareNp, "/develop/headers%"};
			out[3] = {R_SysShare, "/develop/headers%"};
			return true;
		case B_FIND_PATH_LIB_DIRECTORY:
			out[0] = {R_DataNp, "/lib%"};
			out[1] = {R_Data, "/lib%"};
			out[2] = {R_SysLibNp, "/lib%"};
			out[3] = {R_SysLib, "%"};
			return true;
		case B_FIND_PATH_LOG_DIRECTORY:
			out[0] = {R_StateNp, "/log"};
			out[1] = {R_State, "/log"};
			out[2] = {R_SysLogNp, ""};
			out[3] = {R_SysLog, ""};
			return true;
		case B_FIND_PATH_MEDIA_NODES_DIRECTORY:
			out[0] = {R_DataNp, "/add-ons%/media"};
			out[1] = {R_Data, "/add-ons%/media"};
			out[2] = {R_SysLibNp, "/add-ons%/media"};
			out[3] = {R_SysShare, "/add-ons%/media"};
			return true;
		case B_FIND_PATH_PACKAGES_DIRECTORY:
			out[0] = {R_DataNp, "/packages"};
			out[1] = {R_Data, "/packages"};
			out[2] = {R_SysShareNp, "/packages"};
			out[3] = {R_SysShare, "/packages"};
			return true;
		case B_FIND_PATH_PREFERENCES_DIRECTORY:
			out[0] = {R_DataNp, "/preferences"};
			out[1] = {R_Data, "/preferences"};
			out[2] = {R_SysShareNp, "/preferences"};
			out[3] = {R_SysShare, "/preferences"};
			return true;
		case B_FIND_PATH_SERVERS_DIRECTORY:
			out[0] = {R_DataNp, "/servers"};
			out[1] = {R_Data, "/servers"};
			out[2] = {R_SysLibNp, "/servers"};
			out[3] = {R_SysLib, "/servers"};
			return true;
		case B_FIND_PATH_SETTINGS_DIRECTORY:
			out[0] = {R_ConfigNp, ""};
			out[1] = {R_Config, ""};
			out[2] = {R_SysEtcNp, ""};
			out[3] = {R_SysEtc, ""};
			return true;
		case B_FIND_PATH_SOUNDS_DIRECTORY:
			out[0] = {R_DataNp, "/sounds"};
			out[1] = {R_Data, "/sounds"};
			out[2] = {R_SysShareNp, "/sounds"};
			out[3] = {R_SysShare, "/sounds"};
			return true;
		case B_FIND_PATH_SPOOL_DIRECTORY:
			out[0] = {R_StateNp, "/spool"};
			out[1] = {R_State, "/spool"};
			out[2] = {R_SysSpoolNp, ""};
			out[3] = {R_SysSpool, ""};
			return true;
		case B_FIND_PATH_TRANSLATORS_DIRECTORY:
			out[0] = {R_DataNp, "/add-ons%/Translators"};
			out[1] = {R_Data, "/add-ons%/Translators"};
			out[2] = {R_SysLibNp, "/add-ons%/Translators"};
			out[3] = {R_SysShare, "/add-ons%/Translators"};
			return true;
		case B_FIND_PATH_VAR_DIRECTORY:
			out[0] = {R_StateNp, ""};
			out[1] = {R_State, ""};
			out[2] = {R_SysVarNp, ""};
			out[3] = {R_SysVar, ""};
			return true;
		default:
			return false;
	}
}

enum class Built { Ok, Skip, Bad };

Built
build_slot(const Roots& r, path_base_directory base, int index,
	const char* architecture, const char* subPath, std::string& out)
{
	Slot slots[4];
	if (!slots_for(base, slots) || index < 0 || index > 3)
		return Built::Bad;
	std::string root;
	if (!slot_root(r, slots[index].root, root))
		return Built::Skip;
	out = apply_arch(root, slots[index].rel, architecture);
	if (subPath != nullptr) {
		out.push_back('/');
		out += subPath;
	}
	return Built::Ok;
}

status_t
apply_flags(std::string& path, uint32 flags, bool* skip)
{
	*skip = false;
	if ((flags & B_FIND_PATH_CREATE_DIRECTORY) != 0) {
		status_t error = mkdir_p(path);
		if (error != B_OK)
			return error;
	} else if ((flags & B_FIND_PATH_CREATE_PARENT_DIRECTORY) != 0) {
		size_t slash = path.rfind('/');
		if (slash == std::string::npos)
			return B_BAD_VALUE;
		if (slash > 0) {
			status_t error = mkdir_p(path.substr(0, slash));
			if (error != B_OK)
				return error;
		}
	}
	if ((flags & B_FIND_PATH_EXISTING_ONLY) != 0) {
		struct stat st;
		if (lstat(path.c_str(), &st) != 0)
			*skip = true;
	}
	return B_OK;
}

status_t
copy_out(const std::string& path, char* buffer, size_t bufferSize)
{
	if (buffer == nullptr)
		return B_BAD_VALUE;
	if (path.size() + 1 > bufferSize)
		return B_BUFFER_OVERFLOW;
	memcpy(buffer, path.data(), path.size());
	buffer[path.size()] = '\0';
	return B_OK;
}

bool
in_range(const void* pointer, const void* base, int32 size)
{
	if (pointer == nullptr || base == nullptr || size <= 0)
		return false;
	auto p = reinterpret_cast<uintptr_t>(pointer);
	auto start = reinterpret_cast<uintptr_t>(base);
	return p >= start && p < start + static_cast<uintptr_t>(size);
}

status_t
image_path_for(const void* codePointer, std::string& out)
{
	int32 cookie = 0;
	image_info info;
	while (_get_next_image_info(B_CURRENT_TEAM, &cookie, &info, sizeof(info))
			== B_OK) {
		bool match = false;
		if (codePointer == nullptr || codePointer == B_APP_IMAGE_SYMBOL)
			match = info.type == B_APP_IMAGE;
		else {
			match = in_range(codePointer, info.text, info.text_size)
				|| in_range(codePointer, info.data, info.data_size);
		}
		if (!match)
			continue;
		out = info.name;
		return out.empty() ? B_ENTRY_NOT_FOUND : B_OK;
	}
	return B_ENTRY_NOT_FOUND;
}

struct Prefix {
	std::string path;
	int index;
};

void
add_prefix(std::vector<Prefix>& prefixes, const std::string& path, int index)
{
	if (!path.empty())
		prefixes.push_back(Prefix{path, index});
}

int
match_prefix(const std::string& path)
{
	Roots r = roots();
	std::vector<Prefix> prefixes;
	add_prefix(prefixes, r.data_np, 0);
	add_prefix(prefixes, r.config_np, 0);
	add_prefix(prefixes, r.cache_np, 0);
	add_prefix(prefixes, r.state_np, 0);
	add_prefix(prefixes, r.data, 1);
	add_prefix(prefixes, r.config, 1);
	add_prefix(prefixes, r.cache, 1);
	add_prefix(prefixes, r.state, 1);
	add_prefix(prefixes, np(kSysLib), 2);
	add_prefix(prefixes, np(kSysShare), 2);
	add_prefix(prefixes, np(kSysEtc), 2);
	add_prefix(prefixes, np(kSysVar), 2);
	add_prefix(prefixes, np(kSysCache), 2);
	add_prefix(prefixes, np(kSysLog), 2);
	add_prefix(prefixes, np(kSysSpool), 2);
	add_prefix(prefixes, kSysLib, 3);
	add_prefix(prefixes, kSysShare, 3);
	add_prefix(prefixes, kSysEtc, 3);
	add_prefix(prefixes, kSysVar, 3);
	add_prefix(prefixes, kSysCache, 3);
	add_prefix(prefixes, kSysLog, 3);
	add_prefix(prefixes, kSysSpool, 3);

	int best = -1;
	size_t bestLen = 0;
	for (const Prefix& prefix : prefixes) {
		if (prefix.path.size() < bestLen)
			continue;
		if (path.compare(0, prefix.path.size(), prefix.path) != 0)
			continue;
		if (path.size() != prefix.path.size()
			&& path[prefix.path.size()] != '/') {
			continue;
		}
		if (prefix.path.size() >= bestLen) {
			bestLen = prefix.path.size();
			best = prefix.index;
		}
	}
	return best;
}

status_t
path_for_reference(const std::string& reference, const char* architecture,
	path_base_directory base, const char* subPath, uint32 flags,
	char* pathBuffer, size_t bufferSize)
{
	if (base == B_FIND_PATH_IMAGE_PATH)
		return copy_out(reference, pathBuffer, bufferSize);
	if (base == B_FIND_PATH_PACKAGE_PATH)
		return B_NOT_SUPPORTED;
	int index = match_prefix(reference);
	if (index < 0)
		return B_ENTRY_NOT_FOUND;
	std::string built;
	Built result = build_slot(roots(), base, index, arch_or_null(architecture),
		subPath, built);
	if (result == Built::Bad)
		return B_BAD_VALUE;
	if (result == Built::Skip)
		return B_ENTRY_NOT_FOUND;
	bool skip = false;
	status_t error = apply_flags(built, flags, &skip);
	if (error != B_OK)
		return error;
	if (skip)
		return B_ENTRY_NOT_FOUND;
	return copy_out(built, pathBuffer, bufferSize);
}

status_t
find_directory_impl(directory_which which, dev_t volume, bool createIt,
	char* pathString, int32 length)
{
	if (pathString == nullptr || length <= 0)
		return B_BAD_VALUE;
	std::string path;
	status_t error = resolve_which(which, path);
	if (error != B_OK)
		return error;
	if (!boot_volume(volume))
		return B_NOT_SUPPORTED;
	if (static_cast<size_t>(length) < path.size() + 1)
		return B_BUFFER_OVERFLOW;
	if (createIt && !filetree_path(path)) {
		struct stat st;
		if (stat(path.c_str(), &st) != 0) {
			error = mkdir_p(path);
			if (error != B_OK)
				return error;
		}
	}
	memcpy(pathString, path.data(), path.size());
	pathString[path.size()] = '\0';
	return B_OK;
}

status_t
find_paths_impl(const char* architecture, path_base_directory base,
	const char* subPath, uint32 flags, char*** _paths, size_t* _pathCount)
{
	if (_paths == nullptr || _pathCount == nullptr)
		return B_BAD_VALUE;
	if (base == B_FIND_PATH_IMAGE_PATH || base == B_FIND_PATH_PACKAGE_PATH)
		return B_BAD_VALUE;
	Slot slots[4];
	if (!slots_for(base, slots))
		return B_BAD_VALUE;

	const char* arch = arch_or_null(architecture);
	Roots r = roots();
	std::vector<std::string> items;
	for (int i = 0; i < 4; i++) {
		if ((flags & B_FIND_PATHS_USER_ONLY) != 0 && i >= 2)
			continue;
		if ((flags & B_FIND_PATHS_SYSTEM_ONLY) != 0 && i < 2)
			continue;
		std::string built;
		Built result = build_slot(r, base, i, arch, subPath, built);
		if (result == Built::Bad)
			return B_BAD_VALUE;
		if (result == Built::Skip)
			continue;
		bool skip = false;
		status_t error = apply_flags(built, flags, &skip);
		if (error != B_OK)
			return error;
		if (!skip)
			items.push_back(std::move(built));
	}
	if (items.empty())
		return B_ENTRY_NOT_FOUND;

	size_t bytes = items.size() * sizeof(char*);
	for (const std::string& item : items)
		bytes += item.size() + 1;
	auto* block = static_cast<char*>(malloc(bytes));
	if (block == nullptr)
		return B_NO_MEMORY;
	auto* pointers = reinterpret_cast<char**>(block);
	char* cursor = block + items.size() * sizeof(char*);
	for (size_t i = 0; i < items.size(); i++) {
		pointers[i] = cursor;
		memcpy(cursor, items[i].data(), items[i].size() + 1);
		cursor += items[i].size() + 1;
	}
	*_paths = pointers;
	*_pathCount = items.size();
	return B_OK;
}

}  // namespace

extern "C" status_t
find_directory(directory_which which, dev_t volume, bool createIt,
	char* pathString, int32 length)
{
	try {
		return find_directory_impl(which, volume, createIt, pathString, length);
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
__find_directory(directory_which which, dev_t device, bool createIt,
	char* returnedPath, int32 pathLength)
{
	return find_directory(which, device, createIt, returnedPath, pathLength);
}

extern "C" status_t
find_path_etc(const void* codePointer, const char* dependency,
	const char* architecture, path_base_directory baseDirectory,
	const char* subPath, uint32 flags, char* pathBuffer, size_t bufferSize)
{
	if (pathBuffer == nullptr)
		return B_BAD_VALUE;
	if (dependency != nullptr || baseDirectory == B_FIND_PATH_PACKAGE_PATH)
		return B_NOT_SUPPORTED;
	try {
		std::string image;
		status_t error = image_path_for(codePointer, image);
		if (error != B_OK)
			return error;
		return path_for_reference(image, architecture, baseDirectory, subPath,
			flags, pathBuffer, bufferSize);
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
find_path(const void* codePointer, path_base_directory baseDirectory,
	const char* subPath, char* pathBuffer, size_t bufferSize)
{
	return find_path_etc(codePointer, nullptr, nullptr, baseDirectory, subPath,
		0, pathBuffer, bufferSize);
}

extern "C" status_t
__find_path(const void* codePointer, path_base_directory baseDirectory,
	const char* subPath, char* pathBuffer, size_t bufferSize)
{
	return find_path(codePointer, baseDirectory, subPath, pathBuffer, bufferSize);
}

extern "C" status_t
__find_path_etc(const void* codePointer, const char* dependency,
	const char* architecture, path_base_directory baseDirectory,
	const char* subPath, uint32 flags, char* pathBuffer, size_t bufferSize)
{
	return find_path_etc(codePointer, dependency, architecture, baseDirectory,
		subPath, flags, pathBuffer, bufferSize);
}

extern "C" status_t
find_path_for_path_etc(const char* path, const char* dependency,
	const char* architecture, path_base_directory baseDirectory,
	const char* subPath, uint32 flags, char* pathBuffer, size_t bufferSize)
{
	if (path == nullptr || pathBuffer == nullptr)
		return B_BAD_VALUE;
	if (baseDirectory == B_FIND_PATH_IMAGE_PATH)
		return B_BAD_VALUE;
	if (dependency != nullptr || baseDirectory == B_FIND_PATH_PACKAGE_PATH)
		return B_NOT_SUPPORTED;
	try {
		if (strlen(path) >= PATH_MAX)
			return B_NAME_TOO_LONG;
		std::string reference = path;
		char resolved[PATH_MAX];
		if (realpath(path, resolved) != nullptr)
			reference = resolved;
		return path_for_reference(reference, architecture, baseDirectory,
			subPath, flags, pathBuffer, bufferSize);
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
find_path_for_path(const char* path, path_base_directory baseDirectory,
	const char* subPath, char* pathBuffer, size_t bufferSize)
{
	return find_path_for_path_etc(path, nullptr, nullptr, baseDirectory, subPath,
		0, pathBuffer, bufferSize);
}

extern "C" status_t
__find_path_for_path(const char* path, path_base_directory baseDirectory,
	const char* subPath, char* pathBuffer, size_t bufferSize)
{
	return find_path_for_path(path, baseDirectory, subPath, pathBuffer,
		bufferSize);
}

extern "C" status_t
__find_path_for_path_etc(const char* path, const char* dependency,
	const char* architecture, path_base_directory baseDirectory,
	const char* subPath, uint32 flags, char* pathBuffer, size_t bufferSize)
{
	return find_path_for_path_etc(path, dependency, architecture, baseDirectory,
		subPath, flags, pathBuffer, bufferSize);
}

extern "C" status_t
find_paths_etc(const char* architecture, path_base_directory baseDirectory,
	const char* subPath, uint32 flags, char*** _paths, size_t* _pathCount)
{
	try {
		return find_paths_impl(architecture, baseDirectory, subPath, flags,
			_paths, _pathCount);
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
find_paths(path_base_directory baseDirectory, const char* subPath,
	char*** _paths, size_t* _pathCount)
{
	return find_paths_etc(nullptr, baseDirectory, subPath, 0, _paths, _pathCount);
}

extern "C" status_t
__find_paths(path_base_directory baseDirectory, const char* subPath,
	char*** _paths, size_t* _pathCount)
{
	return find_paths(baseDirectory, subPath, _paths, _pathCount);
}

extern "C" status_t
__find_paths_etc(const char* architecture, path_base_directory baseDirectory,
	const char* subPath, uint32 flags, char*** _paths, size_t* _pathCount)
{
	return find_paths_etc(architecture, baseDirectory, subPath, flags, _paths,
		_pathCount);
}
