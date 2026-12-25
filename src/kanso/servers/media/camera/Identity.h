// Who is on the other end of a media_camera connection.
// service_peer_session accepts root or the uid in /run/kanso/active-uid.
// OPEN additionally requires a root-owned executable whose full path is
// in the table at the top of Identity.cpp. That table stands in for
// Cap_Check, which lives inside the VFS process and has no C caller.
// The schema rows for iceweasel and CodyCam are the same decision for a
// new database.
#ifndef KANSO_CAMERA_IDENTITY_H
#define KANSO_CAMERA_IDENTITY_H

#include <sys/types.h>

#include <string>

namespace kanso {
namespace camera {

struct PeerIdentity {
	uid_t uid = 0;
	pid_t pid = 0;
	std::string exe;
	std::string principal;
	bool list_allowed = false;
	bool open_allowed = false;
};

// On success *pidfd is owned by the caller. On failure it is -1.
bool identify_peer(int conn, int* pidfd, PeerIdentity* out, const char** why);

// The process that connected is still that process, and its executable
// is still the principal that was allowed to open a camera.
bool recheck_peer(int pidfd, const PeerIdentity& expected, const char** why);

}  // namespace camera
}  // namespace kanso

#endif
