// The team id other processes know this process by.
//
// Outside a jail it is the pid. Inside a jail (JAIL-001) the pid is the
// jail's own numbering, which no host process can address, so the team
// id is the host pid. The jail's gate tells it: the gate runs in the host
// PID namespace and reads the asker's pid from its socket credentials.
// The answer is cached and dropped in a forked child.
//
// Use Team() wherever a pid names this process to another one: port
// socket names, message sender and reply teams, thread and area info.
// Use getpid() for the kernel's own view: tgkill, /proc/self, and
// comparing a socket peer's pid read inside the same namespace.
#ifndef KANSO_THREAD_TEAM_H
#define KANSO_THREAD_TEAM_H

#include <sys/types.h>

namespace kanso {

pid_t Team();

}  // namespace kanso

#endif  // KANSO_THREAD_TEAM_H
