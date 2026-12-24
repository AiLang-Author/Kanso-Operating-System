// Runs jaild's share sequence outside jaild, for the FileTree tests.
//
//   kanso-jailshare-check <root> <command> [args...]
//
// Started in the folder to share, inside a fresh user and mount
// namespace (unshare -rm): clones the current directory's mount as jaild
// does in the host namespace, refuses the clone for another owner,
// unshares a second mount namespace (the jail's), puts a tmpfs at <root>,
// attaches the clone at <root>/Downloads and runs <command> there.
// Exit 90-99 is a failed step, else the command's exit status.
#include "jail_share.h"

#include <fcntl.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

[[noreturn]] void
Fail(int code, const char* step)
{
	fprintf(stderr, "jailshare-check: %s: %s\n", step, strerror(errno));
	_exit(code);
}

}  // namespace

int
main(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s <root> <command> [args...]\n", argv[0]);
		return 2;
	}
	int other = kanso::jail::OpenShare(AT_FDCWD, ".", getuid() + 1, false,
		false);
	if (other >= 0 || errno != EACCES)
		Fail(90, "a folder of another owner was shared");
	int fd = kanso::jail::OpenShare(AT_FDCWD, ".", getuid(), false, false);
	if (fd < 0)
		Fail(91, "clone the folder's mount");
	if (unshare(CLONE_NEWNS) != 0)
		Fail(92, "jail mount namespace");
	if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
		Fail(93, "private propagation");
	std::string root = argv[1];
	if (mount("tmpfs", root.c_str(), "tmpfs", MS_NOSUID | MS_NODEV, "mode=755")
			!= 0)
		Fail(94, "jail tmpfs");
	std::string target = root + "/Downloads";
	if (mkdir(target.c_str(), 0755) != 0)
		Fail(95, "mount point");
	if (kanso::jail::AttachShare(fd, target.c_str()) != 0)
		Fail(96, "attach the share");
	close(fd);
	if (chdir(target.c_str()) != 0)
		Fail(97, "enter the share");
	execvp(argv[2], argv + 2);
	Fail(98, "run the command");
}
