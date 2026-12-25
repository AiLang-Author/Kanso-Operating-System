// Guest check for OPENFD. Writes a 2.8 MB document, preads a sparse
// 200 MB document, mmaps 50 MB of it, and checks that a refused uid
// gets no blob fd. libkanso dials \0kanso/filetree. The raw peer check
// dials the name in argv[1], default kanso/filetree-test.
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>

#include "fs/vfs_session.h"

namespace {

const char* kSave = "/users/admin/Desktop/openfd-save.bin";
const char* kSparse = "/users/admin/Desktop/openfd-sparse.bin";
const size_t kSaveBytes = 2800000;
const off_t kSparseEnd = 200 * 1024 * 1024;
const size_t kMapBytes = 50 * 1024 * 1024;

int gFail = 0;

void
bad(const char* what)
{
	fprintf(stderr, "FAIL %s\n", what);
	gFail++;
}

void
bad_code(const char* what, long code)
{
	fprintf(stderr, "FAIL %s (%ld)\n", what, code);
	gFail++;
}

int
dial_name(const char* name)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	addr.sun_path[0] = '\0';
	size_t n = strlen(name);
	if (n > sizeof(addr.sun_path) - 2)
		n = sizeof(addr.sun_path) - 2;
	memcpy(addr.sun_path + 1, name, n);
	socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + n);
	if (connect(fd, (struct sockaddr*)&addr, len) != 0) {
		close(fd);
		return -1;
	}
	struct timeval tv;
	tv.tv_sec = 2;
	tv.tv_usec = 0;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	return fd;
}

// Reply text in buf, and the first SCM_RIGHTS fd or -1. -1 if the
// socket itself failed.
int
openfd_once(const char* name, long long id, const char* mode, char* buf,
	size_t cap, int* blob)
{
	*blob = -1;
	int fd = dial_name(name);
	if (fd < 0)
		return -1;
	char line[64];
	int nw = snprintf(line, sizeof(line), "OPENFD %lld %s\n", id, mode);
	// A refused peer is closed before the request is read, so the write
	// can raise SIGPIPE. The refusal text is still sitting to be read.
	signal(SIGPIPE, SIG_IGN);
	if (nw > 0)
		(void)write(fd, line, (size_t)nw);
	struct iovec iov;
	iov.iov_base = buf;
	iov.iov_len = cap;
	alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(int))];
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	ssize_t n = recvmsg(fd, &msg, 0);
	close(fd);
	if (n < 0)
		return -1;
	if ((size_t)n >= cap)
		n = (ssize_t)cap - 1;
	buf[n] = '\0';
	for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL;
		cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS
			&& cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
			memcpy(blob, CMSG_DATA(cmsg), sizeof(*blob));
			break;
		}
	}
	return 0;
}

bool
open_id(const char* path, int mode, long long* id, int* outFd)
{
	int fd = kanso::fs::vfs_open_document(path, mode, false);
	if (fd < 0) {
		bad_code(path, fd);
		return false;
	}
	std::shared_ptr<kanso::fs::Descriptor> node = kanso::fs::lookup(fd);
	if (!node || node->vfs_file_id <= 0) {
		bad(path);
		kanso::fs::close_fd(fd);
		return false;
	}
	*id = node->vfs_file_id;
	*outFd = fd;
	return true;
}

void
check_save()
{
	long long id = 0;
	int fd = -1;
	if (!open_id(kSave, O_RDWR | O_CREAT | O_TRUNC, &id, &fd))
		return;
	std::string bytes(kSaveBytes, '\0');
	for (size_t i = 0; i < bytes.size(); i++)
		bytes[i] = (char)((i * 17 + 3) & 0xff);
	ssize_t n = kanso::fs::vfs_positioned_io(*kanso::fs::lookup(fd), 0, true,
		bytes.data(), bytes.size());
	if (n != (ssize_t)kSaveBytes) {
		bad_code("save write", n);
		kanso::fs::close_fd(fd);
		return;
	}
	kanso::fs::close_fd(fd);
	struct stat st;
	status_t rc = kanso::fs::vfs_stat_path(kSave, &st);
	if (rc != 0 || st.st_size != (off_t)kSaveBytes) {
		bad_code("save size", rc != 0 ? rc : (long)st.st_size);
		return;
	}
	if (!open_id(kSave, O_RDONLY, &id, &fd))
		return;
	char head[4];
	char tail[4];
	auto node = kanso::fs::lookup(fd);
	ssize_t a = kanso::fs::vfs_positioned_io(*node, 0, false, head, 4);
	ssize_t b = kanso::fs::vfs_positioned_io(*node,
		(off_t)kSaveBytes - 4, false, tail, 4);
	if (a != 4 || b != 4 || memcmp(head, bytes.data(), 4) != 0
		|| memcmp(tail, bytes.data() + bytes.size() - 4, 4) != 0) {
		bad("save bytes");
	} else {
		printf("save %lld bytes id %lld\n", (long long)kSaveBytes, id);
	}
	kanso::fs::close_fd(fd);
}

void
check_sparse_and_map()
{
	long long id = 0;
	int fd = -1;
	if (!open_id(kSparse, O_RDWR | O_CREAT | O_TRUNC, &id, &fd))
		return;
	char mark0[4] = {'O', 'F', 'D', '1'};
	char mark1[4] = {'O', 'F', 'D', '2'};
	auto node = kanso::fs::lookup(fd);
	off_t at = kSparseEnd - 4;
	// The 4-byte write stays on the socket. The write past 1 MiB takes
	// the blob fd and extends the same blob.
	ssize_t z = kanso::fs::vfs_positioned_io(*node, 0, true, mark0, 4);
	ssize_t n = kanso::fs::vfs_positioned_io(*node, at, true, mark1, 4);
	if (n != 4 || z != 4) {
		bad_code("sparse write", n);
		kanso::fs::close_fd(fd);
		return;
	}
	kanso::fs::close_fd(fd);
	struct stat st;
	status_t rc = kanso::fs::vfs_stat_path(kSparse, &st);
	if (rc != 0 || st.st_size != kSparseEnd) {
		bad_code("sparse size", rc != 0 ? rc : (long)st.st_size);
		return;
	}
	if (!open_id(kSparse, O_RDONLY, &id, &fd))
		return;
	node = kanso::fs::lookup(fd);
	char got0[4];
	char got1[4];
	ssize_t a = kanso::fs::vfs_positioned_io(*node, 0, false, got0, 4);
	ssize_t b = kanso::fs::vfs_positioned_io(*node, at, false, got1, 4);
	if (a != 4 || b != 4 || memcmp(got0, mark0, 4) != 0
		|| memcmp(got1, mark1, 4) != 0) {
		bad("sparse pread");
	} else {
		printf("pread offsets 0 and %lld id %lld\n", (long long)at, id);
	}
	void* mapped = NULL;
	rc = kanso::fs::vfs_map_document(*node, 0, kMapBytes, false, &mapped);
	if (rc != 0 || mapped == NULL) {
		bad_code("mmap", rc);
	} else {
		char last = ((char*)mapped)[kMapBytes - 1];
		if (memcmp(mapped, mark0, 4) != 0) {
			bad("mmap bytes");
		} else {
			printf("mmap %zu bytes last 0x%02x\n", kMapBytes, (unsigned char)last);
		}
		munmap(mapped, kMapBytes);
	}
	kanso::fs::close_fd(fd);
}

// "ERR <word>\n" and no fd. Anything else, including a bare ERR, fails.
bool
reply_is(const char* buf, int blob, const char* word)
{
	char expect[32];
	snprintf(expect, sizeof(expect), "ERR %s\n", word);
	return strcmp(buf, expect) == 0 && blob < 0;
}

// A directory row has no blob. Mapping it past the socket cap makes
// libkanso send OPENFD, so the errno is errno_of_err_line's, not a guess.
void
check_noblob_errno(const char* path)
{
	int fd = kanso::fs::vfs_open_document(path, O_RDONLY, true);
	if (fd < 0) {
		bad_code("noblob open", fd);
		return;
	}
	std::shared_ptr<kanso::fs::Descriptor> node = kanso::fs::lookup(fd);
	if (!node || node->vfs_file_id <= 0) {
		bad("noblob id");
		kanso::fs::close_fd(fd);
		return;
	}
	kanso::fs::Descriptor as_file;
	as_file.kind = kanso::fs::Kind::File;
	as_file.vfs_file_id = node->vfs_file_id;
	as_file.path = path;
	as_file.linux_fd = -1;
	void* mapped = NULL;
	errno = 0;
	status_t rc = kanso::fs::vfs_map_document(as_file, 0, 2 * 1024 * 1024,
		false, &mapped);
	if (mapped != NULL)
		munmap(mapped, 2 * 1024 * 1024);
	kanso::fs::close_fd(fd);
	if (rc == 0 || errno != ENOENT) {
		bad_code("noblob errno", errno != 0 ? errno : rc);
		return;
	}
	printf("row with no blob errno %d\n", errno);
}

void
check_peers(const char* sock, long long id)
{
	char buf[64];
	int blob = -1;
	if (openfd_once(sock, id, "r", buf, sizeof(buf), &blob) != 0) {
		bad("allowed dial");
		return;
	}
	if (strncmp(buf, "OK", 2) != 0 || blob < 0) {
		fprintf(stderr, "FAIL allowed reply [%s] fd %d\n", buf, blob);
		gFail++;
		if (blob >= 0)
			close(blob);
	} else {
		char mark[4];
		ssize_t n = pread(blob, mark, 4, 0);
		close(blob);
		if (n != 4 || memcmp(mark, "OFD1", 4) != 0)
			bad("allowed fd bytes");
		else
			printf("allowed peer got the blob fd\n");
	}
	if (openfd_once(sock, 999999999LL, "r", buf, sizeof(buf), &blob) != 0) {
		bad("missing dial");
	} else if (!reply_is(buf, blob, "missing")) {
		fprintf(stderr, "FAIL missing reply [%s] fd %d\n", buf, blob);
		gFail++;
		if (blob >= 0)
			close(blob);
	} else {
		printf("missing id reply ERR missing\n");
		check_noblob_errno("/users/admin/Desktop");
	}
	if (openfd_once(sock, id, "nope", buf, sizeof(buf), &blob) != 0) {
		bad("bad line dial");
	} else if (!reply_is(buf, blob, "openfd")) {
		fprintf(stderr, "FAIL bad line reply [%s] fd %d\n", buf, blob);
		gFail++;
		if (blob >= 0)
			close(blob);
	} else {
		printf("bad line stayed openfd\n");
	}

	// A fresh process drops to nobody. setuid in this process can fail
	// once libkanso has started another thread.
	int pipes[2];
	if (pipe(pipes) != 0) {
		bad("pipe");
		return;
	}
	pid_t child = fork();
	if (child < 0) {
		bad("fork");
		return;
	}
	if (child == 0) {
		close(pipes[0]);
		if (dup2(pipes[1], 1) < 0)
			_exit(2);
		close(pipes[1]);
		char idbuf[32];
		snprintf(idbuf, sizeof(idbuf), "%lld", id);
		execl("/proc/self/exe", "openfd_check", "--refuse", sock, idbuf, (char*)NULL);
		_exit(127);
	}
	close(pipes[1]);
	char report[120];
	memset(report, 0, sizeof(report));
	read(pipes[0], report, sizeof(report) - 1);
	close(pipes[0]);
	int status = 0;
	waitpid(child, &status, 0);
	if (strncmp(report, "REFUSED ok", 10) != 0) {
		fprintf(stderr, "FAIL refused peer %s\n", report[0] ? report : "(no report)");
		gFail++;
	} else {
		printf("refused uid 65534 %s", report);
	}
}

int
refuse_main(const char* sock, const char* idText)
{
	if (setgid(65534) != 0 || setuid(65534) != 0 || getuid() != 65534) {
		printf("REFUSED drop errno %d\n", errno);
		return 2;
	}
	long long id = atoll(idText);
	char buf[64];
	int blob = -1;
	if (openfd_once(sock, id, "r", buf, sizeof(buf), &blob) != 0) {
		printf("REFUSED dial\n");
		return 1;
	}
	int word_ok = reply_is(buf, blob, "permission");
	// The accept path answers ERR permission before it reads the line.
	// libkanso maps that word. Retry covers a close that races the write.
	int saw = 0;
	for (int i = 0; i < 8 && saw != EPERM; i++) {
		struct stat st;
		errno = 0;
		status_t rc = kanso::fs::vfs_stat_path("/users/admin", &st);
		if (rc != 0 && errno == EPERM)
			saw = EPERM;
		else
			saw = errno;
	}
	int pass = word_ok && saw == EPERM;
	size_t len = strlen(buf);
	while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
		buf[--len] = '\0';
	printf("REFUSED %s [%s] fd %d errno %d\n", pass ? "ok" : "fail", buf, blob, saw);
	if (blob >= 0)
		close(blob);
	return pass ? 0 : 1;
}

}  // namespace

int
main(int argc, char** argv)
{
	if (argc > 3 && strcmp(argv[1], "--refuse") == 0)
		return refuse_main(argv[2], argv[3]);
	const char* sock = argc > 1 ? argv[1] : "kanso/filetree-test";
	check_save();
	check_sparse_and_map();
	long long id = 0;
	int fd = -1;
	if (open_id(kSparse, O_RDONLY, &id, &fd)) {
		kanso::fs::close_fd(fd);
		check_peers(sock, id);
	}
	kanso::fs::vfs_unlink(kSave, false);
	kanso::fs::vfs_unlink(kSparse, false);
	if (gFail != 0) {
		fprintf(stderr, "%d failed\n", gFail);
		return 1;
	}
	printf("openfd check passed\n");
	return 0;
}
