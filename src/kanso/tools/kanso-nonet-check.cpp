// Host proof of the no-net filter. The child does not unshare a network
// namespace. It sets no_new_privs, installs kanso_install_nonet_seccomp,
// and fexecve's this program, which is the order jaild uses.
//
//   kanso-nonet-check
//       socket and socketpair for AF_UNIX succeed. Any other family
//       returns EAFNOSUPPORT. io_uring_setup returns ENOSYS. A file
//       read succeeds. connect() to 1.1.1.1:443 fails. The network
//       namespace inode matches the parent.
//   kanso-nonet-check --launch <program> [argument...]
//       same filter, then fexecve of that program. The window probe
//       is started this way.

#include "jail_nonet.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sched.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif

static int
die(const char* what)
{
	fprintf(stderr, "nonet: %s: %s\n", what, strerror(errno));
	return 1;
}

static int
check_family(const char* name, int family, int want_ok)
{
	int fd = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (want_ok) {
		if (fd < 0) {
			fprintf(stderr, "nonet: %s socket failed: %s\n", name,
				strerror(errno));
			return 1;
		}
		close(fd);
		int sv[2] = {-1, -1};
		if (socketpair(family, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
			fprintf(stderr, "nonet: %s socketpair failed: %s\n", name,
				strerror(errno));
			return 1;
		}
		close(sv[0]);
		close(sv[1]);
		printf("%s ok\n", name);
		return 0;
	}
	if (fd >= 0 || errno != EAFNOSUPPORT) {
		fprintf(stderr, "nonet: %s socket errno %d\n", name,
			fd >= 0 ? 0 : errno);
		if (fd >= 0)
			close(fd);
		return 1;
	}
	int sv[2] = {-1, -1};
	if (socketpair(family, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0
		|| errno != EAFNOSUPPORT) {
		fprintf(stderr, "nonet: %s socketpair errno %d\n", name, errno);
		if (sv[0] >= 0)
			close(sv[0]);
		if (sv[1] >= 0)
			close(sv[1]);
		return 1;
	}
	printf("%s EAFNOSUPPORT\n", name);
	return 0;
}

static int
read_file(const char* path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return die(path);
	char buf[32];
	ssize_t n = read(fd, buf, sizeof(buf));
	close(fd);
	if (n != 12 || memcmp(buf, "kanso-nonet\n", 12) != 0) {
		fprintf(stderr, "nonet: read %s got %zd\n", path, n);
		return 1;
	}
	printf("read %s ok\n", path);
	return 0;
}

static int
connect_fails()
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		if (errno != EAFNOSUPPORT) {
			fprintf(stderr, "nonet: connect socket errno %d\n", errno);
			return 1;
		}
		printf("connect 1.1.1.1:443 fail\n");
		return 0;
	}
	struct sockaddr_in in;
	memset(&in, 0, sizeof(in));
	in.sin_family = AF_INET;
	in.sin_port = htons(443);
	if (inet_pton(AF_INET, "1.1.1.1", &in.sin_addr) != 1) {
		close(fd);
		return die("inet_pton");
	}
	int rc = connect(fd, reinterpret_cast<struct sockaddr*>(&in), sizeof(in));
	int err = errno;
	close(fd);
	if (rc == 0) {
		fprintf(stderr, "nonet: connect 1.1.1.1:443 succeeded\n");
		return 1;
	}
	printf("connect 1.1.1.1:443 fail (%s)\n", strerror(err));
	return 0;
}

static int
probed(int argc, char** argv)
{
	if (argc != 4)
		return 1;
	struct stat ns;
	if (stat("/proc/self/ns/net", &ns) != 0)
		return die("netns");
	unsigned long long expect = strtoull(argv[3], nullptr, 10);
	if (static_cast<unsigned long long>(ns.st_ino) != expect) {
		fprintf(stderr, "nonet: network namespace changed\n");
		return 1;
	}
	printf("netns host\n");
	if (check_family("AF_UNIX", AF_UNIX, 1) != 0)
		return 1;
	if (check_family("AF_INET", AF_INET, 0) != 0)
		return 1;
	if (check_family("AF_INET6", AF_INET6, 0) != 0)
		return 1;
	long ur = syscall(SYS_io_uring_setup, 8, nullptr);
	if (ur >= 0 || errno != ENOSYS) {
		fprintf(stderr, "nonet: io_uring_setup errno %d\n",
			ur >= 0 ? 0 : errno);
		return 1;
	}
	printf("io_uring_setup ENOSYS\n");
	if (read_file(argv[2]) != 0)
		return 1;
	if (connect_fails() != 0)
		return 1;
	printf("nonet ok\n");
	return 0;
}

static int
exec_at(int fd, char** argv)
{
	extern char** environ;
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
		return die("no_new_privs");
	if (!kanso_install_nonet_seccomp())
		return die("seccomp");
	syscall(SYS_execveat, fd, "", argv, environ, AT_EMPTY_PATH);
	return die("fexecve");
}

static int
launch(int argc, char** argv)
{
	if (argc < 3) {
		fprintf(stderr, "nonet: --launch needs a program\n");
		return 2;
	}
	int fd = open(argv[2], O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return die(argv[2]);
	pid_t pid = fork();
	if (pid < 0)
		return die("fork");
	if (pid == 0) {
		char* args[64];
		int n = argc - 2;
		if (n > 62)
			_exit(2);
		for (int i = 0; i < n; i++)
			args[i] = argv[i + 2];
		args[n] = nullptr;
		_exit(exec_at(fd, args));
	}
	close(fd);
	int status = 0;
	if (waitpid(pid, &status, 0) < 0)
		return die("wait");
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "nonet: launched program status %d\n", status);
		return 1;
	}
	return 0;
}

int
main(int argc, char** argv)
{
	if (argc >= 2 && strcmp(argv[1], "--probed") == 0)
		return probed(argc, argv);
	if (argc >= 2 && strcmp(argv[1], "--launch") == 0)
		return launch(argc, argv);

	char path[] = "/tmp/kanso-nonet-XXXXXX";
	int file = mkstemp(path);
	if (file < 0)
		return die("mkstemp");
	if (write(file, "kanso-nonet\n", 12) != 12) {
		close(file);
		unlink(path);
		return die("write");
	}
	close(file);
	struct stat ns;
	if (stat("/proc/self/ns/net", &ns) != 0) {
		unlink(path);
		return die("netns");
	}
	int self = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
	if (self < 0) {
		unlink(path);
		return die("self");
	}
	char ino[32];
	snprintf(ino, sizeof(ino), "%llu",
		static_cast<unsigned long long>(ns.st_ino));
	pid_t pid = fork();
	if (pid < 0) {
		unlink(path);
		return die("fork");
	}
	if (pid == 0) {
		char arg0[] = "kanso-nonet-check";
		char arg1[] = "--probed";
		char* args[] = {arg0, arg1, path, ino, nullptr};
		_exit(exec_at(self, args));
	}
	close(self);
	int status = 0;
	if (waitpid(pid, &status, 0) < 0) {
		unlink(path);
		return die("wait");
	}
	unlink(path);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "nonet: child status %d\n", status);
		return 1;
	}
	return 0;
}
