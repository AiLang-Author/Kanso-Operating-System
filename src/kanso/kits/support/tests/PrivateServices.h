#ifndef PRIVATE_SERVICES_H
#define PRIVATE_SERVICES_H


#include <gtest/gtest.h>

#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>


// Published ports and services are abstract sockets, which other processes of
// the same user find as well. A test program that includes this file runs in a
// network namespace of its own, so that its stand-ins do not disturb the
// desktop or tests that run at the same time.
class PrivateServices : public testing::Environment {
public:
	void SetUp() override
	{
		if (IsPrivate())
			return;

		// Only a process with one thread may enter a user namespace, and
		// libkanso has started some. A child has one, as long as fork()
		// does not start them again there, and runs the program once more.
		fflush(NULL);
		setenv(kVariable, "1", 1);
		const pid_t child = syscall(SYS_fork);
		if (child == 0) {
			_Enter();
			_exit(kNotPrivate);
		}
		unsetenv(kVariable);
		int status = 0;
		if (child < 0 || waitpid(child, &status, 0) != child)
			return;
		if (WIFSIGNALED(status)) {
			signal(WTERMSIG(status), SIG_DFL);
			raise(WTERMSIG(status));
		}
		if (WEXITSTATUS(status) != kNotPrivate)
			_exit(WEXITSTATUS(status));
	}

	static bool IsPrivate()
	{
		return getenv(kVariable) != NULL;
	}

private:
	static const int kNotPrivate = 125;
	static constexpr const char* kVariable = "KANSO_TEST_PRIVATE_SERVICES";

	static void _Enter()
	{
		const unsigned uid = geteuid();
		const unsigned gid = getegid();
		if (unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0)
			return;
		_Write("/proc/self/setgroups", "deny");
		_Write("/proc/self/uid_map", uid);
		_Write("/proc/self/gid_map", gid);

		static char arguments[65536];
		int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
		const ssize_t size = read(fd, arguments, sizeof(arguments) - 1);
		static char* argv[256];
		int argc = 0;
		for (ssize_t at = 0; at < size && argc < 255;
				at += strlen(arguments + at) + 1) {
			argv[argc++] = arguments + at;
		}
		execv("/proc/self/exe", argv);
	}

	static void _Write(const char* path, const char* text)
	{
		int fd = open(path, O_WRONLY | O_CLOEXEC);
		if (fd < 0 || dprintf(fd, "%s", text) < 0)
			perror(path);
		close(fd);
	}

	static void _Write(const char* path, unsigned id)
	{
		char line[64];
		snprintf(line, sizeof(line), "%u %u 1", id, id);
		_Write(path, line);
	}
};


inline testing::Environment* const gPrivateServices
	= testing::AddGlobalTestEnvironment(new PrivateServices);


#endif	// PRIVATE_SERVICES_H
