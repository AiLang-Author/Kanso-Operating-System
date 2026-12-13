// The load_image side of JAIL-001. A binary the sandbox catalog lists is
// never executed by the caller: the child load_image forks asks
// kanso-jaild (@kanso/init/jail) to build the jail and start it, then
// stands in for it. resume_thread, wait_for_thread and kill_thread act
// on that stand-in; its exit status is the jailed program's, and when it
// dies the launcher kills the jail.
#ifndef KANSO_THREAD_JAIL_CLIENT_H
#define KANSO_THREAD_JAIL_CLIENT_H

#include <stddef.h>

#include <string>

namespace kanso {

// The sandbox catalog Init writes from the VFS sandboxes table.
constexpr const char* kSandboxCatalog = "/run/kanso/sandboxes.tab";

// 1 when the catalog lists binary (id set), 0 when it does not, -1 when
// the catalog exists but cannot be read (the caller refuses the launch).
int JailCatalogId(const char* binary, const char* catalog, std::string* id);

// The LAUNCH request for id with argv[0..argc). False when an argument
// could be taken for an option or holds a control character.
bool JailRequestText(const std::string& id, int argc,
	const char* const* argv, std::string* out);

// The forked child. Writes the ready byte, waits for the resume byte,
// sends the request, and reports like an exec: an errno on statusWrite
// when the jail was refused, the pipe closed when it started. Then it
// waits for the jail and exits with its status. No allocation.
[[noreturn]] void JailClientRun(int resumeRead, int statusWrite,
	int readyWrite, const char* request, size_t length);

}  // namespace kanso

#endif  // KANSO_THREAD_JAIL_CLIENT_H
