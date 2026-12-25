// Who is on the other end of a media_camera connection.
// service_peer_session accepts root or the uid in /run/kanso/active-uid.
// LIST is open to any such peer. The uid 0 shortcut is that accept, so
// the test tool can LIST. OPEN asks FileTree with CAPCHECK
// (docs/plan/SANDBOX.md, "Audio"). FileTree answers OK or ERR permission.
// kanso-camera keeps no table of programs and does not open Postgres.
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

// CAPCHECK device camera capture. consumer_pidfd >= 0 sends two handles
// (this peer, then the consumer). Otherwise the peer is the subject.
// On yes *principal is the subject's executable, the catalog binary_path.
// FileTree's own answer is only OK or ERR permission.
bool capcheck(int peer_pidfd, int consumer_pidfd, std::string* principal,
	const char** why);

// FileTree still grants the process these handles named. A no drops the
// stream. The line names no app.
bool recheck_peer(int pidfd, int consumer_pidfd, const char** why);

}  // namespace camera
}  // namespace kanso

#endif
