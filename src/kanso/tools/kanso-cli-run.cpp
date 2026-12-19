// /pkg/bin/<command> is a symlink to this program. It runs as the user
// who typed the command. A package marked net no gets jaild's no-net
// seccomp filter before the real program starts. This file is not
// setuid and it sets no file capabilities.
#include "jail_nonet.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/prctl.h>
#include <sys/stat.h>

#include <string>

static const char kRoot[] = "/var/lib/kanso/cli";

static bool
name_ok(const char *s)
{
	if (s == nullptr || s[0] == '\0' || strlen(s) > 64)
		return false;
	for (const char *p = s; *p != '\0'; p++) {
		unsigned char c = (unsigned char)*p;
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '_'
			|| c == '+' || c == '-')
			continue;
		return false;
	}
	return strcmp(s, ".") != 0 && strcmp(s, "..") != 0;
}

static bool
under_root(const std::string &path)
{
	const std::string prefix = std::string(kRoot) + "/";
	if (path.compare(0, prefix.size(), prefix) != 0)
		return false;
	if (path.find("/../") != std::string::npos || path.find("/./") != std::string::npos)
		return false;
	if (path.size() >= 3 && path.compare(path.size() - 3, 3, "/..") == 0)
		return false;
	return true;
}

int
main(int argc, char **argv)
{
	if (argc < 1 || argv[0] == nullptr)
		return 127;
	const char *base = strrchr(argv[0], '/');
	base = base == nullptr ? argv[0] : base + 1;
	if (!name_ok(base))
		return 127;
	std::string index = std::string(kRoot) + "/index/" + base;
	FILE *f = fopen(index.c_str(), "re");
	if (f == nullptr)
		return 127;
	char net[16];
	char exec_path[1024];
	if (fgets(net, sizeof(net), f) == nullptr
		|| fgets(exec_path, sizeof(exec_path), f) == nullptr) {
		fclose(f);
		return 127;
	}
	fclose(f);
	size_t nl = strlen(net);
	if (nl > 0 && net[nl - 1] == '\n')
		net[nl - 1] = '\0';
	nl = strlen(exec_path);
	if (nl > 0 && exec_path[nl - 1] == '\n')
		exec_path[nl - 1] = '\0';
	bool no_net = strcmp(net, "net no") == 0;
	bool yes_net = strcmp(net, "net yes") == 0;
	if (!no_net && !yes_net)
		return 127;
	if (!under_root(exec_path))
		return 127;
	struct stat st;
	if (lstat(exec_path, &st) != 0 || !S_ISREG(st.st_mode))
		return 127;
	if ((st.st_mode & 07000) != 0)
		return 127;
	if (no_net) {
		if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
			return 127;
		if (!kanso_install_nonet_seccomp())
			return 127;
	}
	execv(exec_path, argv);
	return 127;
}
