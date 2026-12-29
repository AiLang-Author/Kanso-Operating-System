// Copies files a person picked into a jail's private /tmp.
//
// A jail cannot read outside its own folders: FileTree checks the reader on
// every request, so a descriptor to a file in Documents is of no use there.
// The copy is also the safer hand-over. The jailed program cannot change the
// original and does not learn where it is.
//
// The jailed program owns the destination folder and may be hostile. Every
// step works from a directory descriptor, follows no link, and creates only
// new files.
#ifndef KANSO_FILEPICKER_JAIL_COPY_H
#define KANSO_FILEPICKER_JAIL_COPY_H

#include <sys/types.h>

#include <functional>
#include <string>

namespace kanso {
namespace filepicker {

struct Jail {
	std::string id;        // catalog id, "iceweasel"
	std::string instance;  // the number kanso-jaild gave this run
	uid_t uid = 0;
};

// Reads the text of /proc/<pid>/cgroup. True only for a process kanso-jaild
// put in a jail of uid's session: 0::/kanso/session-<uid>/jail-<id>-<number>.
bool parse_jail_cgroup(const std::string& text, uid_t uid, Jail* jail);

// The jail's /tmp as the host sees it. -1 when it cannot be opened.
int open_jail_tmp(const Jail& jail);

// Turns the picked path into one without links. A link the person made is
// followed. One inside shared, the real path of the folder the jail can write
// to, is refused: the jailed program may have planted it.
bool resolve_pick(const std::string& path, const std::string& shared,
	std::string* source);

// Copies source into a new folder under tmpFd. *jailPath is the copy's path
// as the jail sees it. cancelled is asked between blocks. On failure nothing
// is left behind and *why is one word for the reply. A link anywhere in
// source fails; see resolve_pick.
bool copy_into_jail(int tmpFd, const Jail& jail, const std::string& source,
	const std::string& name, const std::function<bool()>& cancelled,
	std::string* jailPath, std::string* why);

// Removes one copy made by copy_into_jail.
void discard_copy(int tmpFd, const std::string& jailPath);

// Removes the copies of runs that ended. isRunning is asked for each number.
void purge_ended_runs(int tmpFd,
	const std::function<bool(const std::string&)>& isRunning);

}  // namespace filepicker
}  // namespace kanso

#endif
