// Abstract socket that carries file descriptors.
// service_listen / service_connect use \0kanso/<uid>/service/<name>.
// The system variants use \0kanso/system/service/<name>, one name for
// every account. Ports cannot take the ring memfd: read_port drops
// SCM_RIGHTS.
#ifndef KANSO_SERVICE_FD_H
#define KANSO_SERVICE_FD_H

#include <stddef.h>
#include <sys/socket.h>
#include <sys/types.h>

namespace kanso {
namespace media {

int service_listen(const char* name);
int service_connect(const char* name);
int service_listen_system(const char* name);
int service_connect_system(const char* name);

// 0 when the peer uid is root or the uid in /run/kanso/active-uid, and
// SO_PEERPIDFD still names that process. *pidfd receives the handle.
// The caller closes it. A refused peer leaves *pidfd at -1.
int service_peer_session(int fd, int* pidfd);
int service_send_fds(int fd, const void* header, size_t headerSize,
	const int* fds, size_t fdCount);
int service_recv_fds(int fd, void* header, size_t headerSize, int* fds,
	size_t fdCapacity);

}  // namespace media
}  // namespace kanso

#endif
