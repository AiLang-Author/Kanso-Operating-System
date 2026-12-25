// Talks to \0kanso/system/service/media_camera.
// list prints the device lines. open asks for one stream and, when the
// service agrees, waits for one I420 frame. open-for does the same with
// another process's pidfd attached, as media_server forwards a consumer:
// kanso-camera must refuse it unless this program is a system service.
// watch reads the status socket.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "RingFormat.h"
#include "ServiceFd.h"
#include "pidfd_compat.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <poll.h>

namespace {

// The line with one descriptor on it (SCM_RIGHTS).
bool
send_line_fd(int fd, const char* line, int pass)
{
	size_t n = strlen(line);
	struct iovec iov;
	iov.iov_base = const_cast<char*>(line);
	iov.iov_len = n;
	alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(int))];
	memset(control, 0, sizeof(control));
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
	cm->cmsg_level = SOL_SOCKET;
	cm->cmsg_type = SCM_RIGHTS;
	cm->cmsg_len = CMSG_LEN(sizeof(int));
	memcpy(CMSG_DATA(cm), &pass, sizeof(int));
	return sendmsg(fd, &msg, MSG_NOSIGNAL) == static_cast<ssize_t>(n);
}

bool
send_line(int fd, const char* line)
{
	size_t n = strlen(line);
	ssize_t w = send(fd, line, n, MSG_NOSIGNAL);
	return w == static_cast<ssize_t>(n);
}

// One SEQPACKET. *got is the text length. Up to two fds come back.
bool
recv_reply(int fd, char* buf, size_t cap, size_t* got, int* memfd, int* eventfd)
{
	*got = 0;
	*memfd = -1;
	*eventfd = -1;
	iovec iov;
	iov.iov_base = buf;
	iov.iov_len = cap - 1;
	char control[CMSG_SPACE(sizeof(int) * 2)];
	msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	ssize_t n = recvmsg(fd, &msg, 0);
	if (n < 0)
		return false;
	buf[n] = '\0';
	*got = static_cast<size_t>(n);
	int fds[2] = {-1, -1};
	int count = 0;
	for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
		cmsg = CMSG_NXTHDR(&msg, cmsg)) {
		if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
			continue;
		size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
		size_t nfds = bytes / sizeof(int);
		const int* incoming = reinterpret_cast<const int*>(CMSG_DATA(cmsg));
		for (size_t i = 0; i < nfds; i++) {
			if (count < 2)
				fds[count] = incoming[i];
			else
				close(incoming[i]);
			count++;
		}
	}
	*memfd = fds[0];
	*eventfd = fds[1];
	return true;
}

int
wait_one_frame(int memfd, int eventfd)
{
	struct stat st;
	if (fstat(memfd, &st) != 0 || st.st_size < static_cast<off_t>(sizeof(kanso::camera::CameraRingHeader))) {
		fprintf(stderr, "kanso-camera-test: memfd is short\n");
		return 1;
	}
	void* map = mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ,
		MAP_SHARED, memfd, 0);
	if (map == MAP_FAILED) {
		fprintf(stderr, "kanso-camera-test: mmap failed\n");
		return 1;
	}
	pollfd pfd;
	pfd.fd = eventfd;
	pfd.events = POLLIN;
	int pr = poll(&pfd, 1, 3000);
	if (pr <= 0) {
		fprintf(stderr, "kanso-camera-test: no frame within 3s\n");
		munmap(map, static_cast<size_t>(st.st_size));
		return 2;
	}
	uint64_t kicks = 0;
	if (read(eventfd, &kicks, sizeof(kicks)) < 0 && errno != EAGAIN) {
		fprintf(stderr, "kanso-camera-test: eventfd read failed\n");
		munmap(map, static_cast<size_t>(st.st_size));
		return 1;
	}
	auto* header = static_cast<kanso::camera::CameraRingHeader*>(map);
	uint32_t index = __atomic_load_n(&header->write_index, __ATOMIC_ACQUIRE);
	if (header->magic != kanso::camera::kRingMagic
		|| header->format != kanso::camera::kRingFormatI420
		|| index == 0 || header->slot_count == 0) {
		fprintf(stderr, "kanso-camera-test: bad ring header\n");
		munmap(map, static_cast<size_t>(st.st_size));
		return 1;
	}
	uint32_t slot = (index - 1) % header->slot_count;
	const uint8_t* base = static_cast<const uint8_t*>(map);
	const uint8_t* y = base + sizeof(*header)
		+ static_cast<size_t>(slot) * header->slot_bytes;
	uint64_t sum = 0;
	uint32_t pixels = header->width * header->height;
	if (header->slot_bytes < pixels) {
		fprintf(stderr, "kanso-camera-test: slot smaller than the Y plane\n");
		munmap(map, static_cast<size_t>(st.st_size));
		return 1;
	}
	for (uint32_t i = 0; i < pixels; i++)
		sum += y[i];
	printf("frame %u %u %u ysum %llu\n", header->width, header->height,
		index, static_cast<unsigned long long>(sum));
	munmap(map, static_cast<size_t>(st.st_size));
	return 0;
}

}  // namespace

int
main(int argc, char** argv)
{
	const char* cmd = argc > 1 ? argv[1] : "list";
	bool watch = strcmp(cmd, "watch") == 0;
	const char* service = watch ? "media_camera_status" : "media_camera";
	int fd = kanso::media::service_connect_system(service);
	if (fd < 0) {
		fprintf(stderr, "kanso-camera-test: connect failed: %s\n",
			strerror(errno));
		return 1;
	}
	char request[256];
	int pass = -1;
	if (strcmp(cmd, "open-for") == 0) {
		if (argc < 7) {
			fprintf(stderr, "usage: kanso-camera-test open-for <pid> <id> <w> <h> <fps>\n");
			close(fd);
			return 1;
		}
		pass = pidfd_open(static_cast<pid_t>(atoi(argv[2])), 0);
		if (pass < 0) {
			fprintf(stderr, "kanso-camera-test: pidfd_open: %s\n", strerror(errno));
			close(fd);
			return 1;
		}
		snprintf(request, sizeof(request), "OPEN %s %s %s %s\n",
			argv[3], argv[4], argv[5], argv[6]);
	} else if (strcmp(cmd, "list") == 0) {
		snprintf(request, sizeof(request), "LIST\n");
	} else if (strcmp(cmd, "watch") == 0) {
		snprintf(request, sizeof(request), "WATCH\n");
	} else if (strcmp(cmd, "revoke") == 0) {
		snprintf(request, sizeof(request), "REVOKE\n");
	} else if (strcmp(cmd, "open") == 0) {
		if (argc < 6) {
			fprintf(stderr, "usage: kanso-camera-test open <id> <w> <h> <fps>\n");
			close(fd);
			return 1;
		}
		snprintf(request, sizeof(request), "OPEN %s %s %s %s\n",
			argv[2], argv[3], argv[4], argv[5]);
	} else if (strcmp(cmd, "close") == 0) {
		if (argc < 3)
			snprintf(request, sizeof(request), "CLOSE\n");
		else
			snprintf(request, sizeof(request), "CLOSE %s\n", argv[2]);
	} else {
		fprintf(stderr, "usage: kanso-camera-test [list|open|open-for|close|watch|revoke]\n");
		close(fd);
		return 1;
	}
	bool sent = pass >= 0 ? send_line_fd(fd, request, pass) : send_line(fd, request);
	if (pass >= 0)
		close(pass);
	if (!sent) {
		fprintf(stderr, "kanso-camera-test: send failed\n");
		close(fd);
		return 1;
	}
	char reply[8192];
	size_t got = 0;
	int memfd = -1;
	int eventfd = -1;
	if (!recv_reply(fd, reply, sizeof(reply), &got, &memfd, &eventfd)) {
		fprintf(stderr, "kanso-camera-test: recv failed: %s\n", strerror(errno));
		close(fd);
		return 1;
	}
	fwrite(reply, 1, got, stdout);
	if (got == 0 || reply[got - 1] != '\n')
		fputc('\n', stdout);
	int rc = strncmp(reply, "ERR", 3) == 0 ? 1 : 0;
	if (rc == 0 && strcmp(cmd, "open") == 0 && memfd >= 0 && eventfd >= 0)
		rc = wait_one_frame(memfd, eventfd);
	if (memfd >= 0)
		close(memfd);
	if (eventfd >= 0)
		close(eventfd);
	close(fd);
	return rc;
}
