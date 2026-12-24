#pragma once

#include <string>

#include <sys/types.h>

// A worker calls this after the session peer check. A request whose first
// line is not "CLI " is left in already and this returns false, so the
// worker reads it as LAUNCH. A CLI request is answered here, including
// OK / ERR / EXIT, and this returns true.
bool kanso_cli_claim(int conn, uid_t uid, gid_t gid, std::string* already);
