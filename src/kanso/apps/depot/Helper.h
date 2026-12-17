#ifndef DEPOT_HELPER_H
#define DEPOT_HELPER_H

#include "Catalog.h"

#include <string>
#include <vector>

// Talks to kpac-activate on the abstract socket \0kanso/kpac.
// The password is used for one request and is not logged.

struct HelperResult {
	int status;
	std::string line;
	std::vector<InstalledPackage> installed;
};

// 1 when user is [A-Za-z0-9_]{1,32}, the password is 1..128 bytes with
// no newline, and name is null or a package name. Nothing is copied.
int HelperAccepts(const char *user, const char *pass, const char *name);

// 0 when a reply arrived. status is the helper's STATUS number.
// -1 when the helper could not be reached.
int HelperList(HelperResult *out);
int HelperInstall(const char *user, const char *pass, int pkg_fd,
	HelperResult *out);
int HelperRemove(const char *user, const char *pass, const char *name,
	HelperResult *out);

#endif
