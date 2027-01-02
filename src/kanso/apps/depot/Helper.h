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
// Install or update name with every file its plan needs, in one request.
// The files come from kpac_install_plan_catalog. When it fails, status is
// not 0 and line says why.
int HelperApply(const char *user, const char *pass, const char *name,
	bool update, const std::vector<int> &fds, HelperResult *out);
// The helper's answer to HelperApply. 0 when it is one, -1 when it is not.
int HelperApplyReply(const std::string &text, HelperResult *out);
// What the service would say to a request for the system package, without a
// password and without a change: installing the file, or going back to the
// version before this one (pkg_fd -1).
int HelperSystemPlan(const char *user, int pkg_fd, HelperResult *out);
// Puts the version before this one back.
int HelperSystemGoBack(const char *user, const char *pass, HelperResult *out);
int HelperRemove(const char *user, const char *pass, const char *name,
	HelperResult *out);

#endif
