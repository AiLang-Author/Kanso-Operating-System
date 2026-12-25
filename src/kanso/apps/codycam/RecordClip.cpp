#include "RecordClip.h"

#include "RingFormat.h"
#include "ServiceFd.h"

#include <File.h>
#include <MediaDefs.h>
#include <MediaFile.h>
#include <MediaFormats.h>
#include <MediaTrack.h>
#include <OS.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <poll.h>
#include <unistd.h>

namespace {

bool
send_line(int fd, const char* line)
{
	size_t n = strlen(line);
	return send(fd, line, n, MSG_NOSIGNAL) == static_cast<ssize_t>(n);
}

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
	for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL;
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

bool
first_device(const char* text, char* id, size_t cap)
{
	const char* line = text;
	while (line != NULL && *line != '\0') {
		if (strncmp(line, "DEV ", 4) == 0) {
			const char* start = line + 4;
			const char* end = start;
			while (*end != '\0' && *end != ' ' && *end != '\n')
				end++;
			size_t n = static_cast<size_t>(end - start);
			if (n == 0 || n + 1 > cap)
				return false;
			memcpy(id, start, n);
			id[n] = '\0';
			return true;
		}
		line = strchr(line, '\n');
		if (line != NULL)
			line++;
	}
	return false;
}

status_t
find_mov(media_file_format* out)
{
	int32 cookie = 0;
	media_file_format format;
	while (get_next_file_format(&cookie, &format) == B_OK) {
		if (strcmp(format.short_name, "mov") == 0) {
			*out = format;
			return B_OK;
		}
	}
	return B_MEDIA_NO_HANDLER;
}

void
close_fd(int* fd)
{
	if (*fd >= 0)
		close(*fd);
	*fd = -1;
}

}

status_t
codycam_record(const char* path, int seconds)
{
	if (path == NULL || path[0] == '\0' || seconds < 1)
		return B_BAD_VALUE;

	int fd = kanso::media::service_connect_system("media_camera");
	if (fd < 0) {
		fprintf(stderr, "CodyCam: camera service: %s\n", strerror(errno));
		return B_ERROR;
	}
	if (!send_line(fd, "LIST\n")) {
		close(fd);
		return B_ERROR;
	}
	char reply[16384];
	size_t got = 0;
	int memfd = -1;
	int eventfd = -1;
	if (!recv_reply(fd, reply, sizeof(reply), &got, &memfd, &eventfd)) {
		close(fd);
		return B_ERROR;
	}
	close_fd(&memfd);
	close_fd(&eventfd);
	char id[80];
	if (!first_device(reply, id, sizeof(id))) {
		fprintf(stderr, "CodyCam: no camera\n");
		close(fd);
		return B_NAME_NOT_FOUND;
	}

	char request[160];
	snprintf(request, sizeof(request), "OPEN %s 1280 720 30\n", id);
	if (!send_line(fd, request)
		|| !recv_reply(fd, reply, sizeof(reply), &got, &memfd, &eventfd)) {
		close(fd);
		return B_ERROR;
	}
	unsigned width = 0;
	unsigned height = 0;
	unsigned fps = 0;
	unsigned slots = 0;
	if (strncmp(reply, "OK ", 3) != 0 || memfd < 0 || eventfd < 0
		|| sscanf(reply, "OK %u %u %u %u", &width, &height, &fps, &slots) != 4
		|| width < 2 || height < 2 || (width & 1) != 0 || (height & 1) != 0
		|| slots == 0) {
		fprintf(stderr, "CodyCam: open: %s", reply);
		close_fd(&memfd);
		close_fd(&eventfd);
		close(fd);
		return B_PERMISSION_DENIED;
	}

	struct stat st;
	if (fstat(memfd, &st) != 0) {
		close_fd(&memfd);
		close_fd(&eventfd);
		close(fd);
		return B_ERROR;
	}
	void* map = mmap(NULL, static_cast<size_t>(st.st_size), PROT_READ,
		MAP_SHARED, memfd, 0);
	if (map == MAP_FAILED) {
		close_fd(&memfd);
		close_fd(&eventfd);
		close(fd);
		return B_ERROR;
	}
	kanso::camera::CameraRingHeader* header =
		static_cast<kanso::camera::CameraRingHeader*>(map);

	media_file_format mov;
	status_t status = find_mov(&mov);
	BFile out;
	if (status == B_OK)
		status = out.SetTo(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	BMediaFile* dest = NULL;
	BMediaTrack* track = NULL;
	if (status == B_OK) {
		dest = new BMediaFile(&out, &mov);
		status = dest->InitCheck();
	}
	if (status == B_OK) {
		media_format raw;
		memset(&raw, 0, sizeof(raw));
		raw.type = B_MEDIA_RAW_VIDEO;
		raw.u.raw_video.field_rate = fps > 0 ? fps : 30;
		raw.u.raw_video.display.format = B_YUV420;
		raw.u.raw_video.display.line_width = width;
		raw.u.raw_video.display.line_count = height;
		raw.u.raw_video.display.bytes_per_row = width;
		media_codec_info codec;
		media_format encoded;
		int32 cookie = 0;
		status = get_next_encoder(&cookie, &mov, &raw, &encoded, &codec);
		if (status == B_OK) {
			track = dest->CreateTrack(&raw, &codec);
			if (track == NULL || track->InitCheck() != B_OK)
				status = B_ERROR;
		}
	}
	if (status == B_OK)
		status = dest->CommitHeader();
	if (status != B_OK) {
		fprintf(stderr, "CodyCam: media file: %" B_PRIx32 "\n", status);
		delete dest;
		munmap(map, static_cast<size_t>(st.st_size));
		close_fd(&memfd);
		close_fd(&eventfd);
		send_line(fd, "CLOSE\n");
		close(fd);
		return status;
	}

	uint32_t seen = 0;
	int written = 0;
	bigtime_t deadline = system_time() + (bigtime_t)seconds * 1000000;
	while (system_time() < deadline) {
		pollfd pfd;
		pfd.fd = eventfd;
		pfd.events = POLLIN;
		int wait = 500;
		if (poll(&pfd, 1, wait) <= 0)
			continue;
		uint64_t kicks = 0;
		if (read(eventfd, &kicks, sizeof(kicks)) < 0 && errno != EAGAIN)
			break;
		uint32_t index = __atomic_load_n(&header->write_index, __ATOMIC_ACQUIRE);
		if (header->magic != kanso::camera::kRingMagic || index == 0
			|| index == seen) {
			continue;
		}
		uint32_t slot = (index - 1) % header->slot_count;
		const uint8_t* base = static_cast<const uint8_t*>(map);
		const uint8_t* picture = base + sizeof(*header)
			+ static_cast<size_t>(slot) * header->slot_bytes;
		media_encode_info info;
		memset(&info, 0, sizeof(info));
		info.start_time = static_cast<bigtime_t>(header->mono_ns[slot] / 1000);
		info.flags = B_MEDIA_KEY_FRAME;
		status = track->WriteFrames(picture, 1, &info);
		if (status != B_OK) {
			fprintf(stderr, "CodyCam: frame: %" B_PRIx32 "\n", status);
			break;
		}
		seen = index;
		written++;
	}
	int64 none = 0;
	media_encode_info flush;
	memset(&flush, 0, sizeof(flush));
	track->WriteFrames(NULL, none, &flush);
	dest->CloseFile();
	fprintf(stderr, "CodyCam: %d frames -> %s\n", written, path);
	delete dest;
	munmap(map, static_cast<size_t>(st.st_size));
	close_fd(&memfd);
	close_fd(&eventfd);
	send_line(fd, "CLOSE\n");
	close(fd);
	chmod(path, 0644);
	if (status != B_OK)
		return status;
	return written > 0 ? B_OK : B_TIMED_OUT;
}

status_t
codycam_probe(const char* path)
{
	BFile file(path, B_READ_ONLY);
	status_t status = file.InitCheck();
	if (status != B_OK)
		return status;
	BMediaFile movie(&file);
	status = movie.InitCheck();
	if (status != B_OK) {
		fprintf(stderr, "CodyCam: probe open %" B_PRIx32 "\n", status);
		return status;
	}
	BMediaTrack* track = movie.TrackAt(0);
	if (track == NULL || track->InitCheck() != B_OK)
		return B_ERROR;
	int count = 0;
	bigtime_t last = 0;
	while (true) {
		char* chunk = NULL;
		int32 size = 0;
		media_header header;
		memset(&header, 0, sizeof(header));
		status = track->ReadChunk(&chunk, &size, &header);
		if (status != B_OK)
			break;
		if (size > 0)
			count++;
		last = header.start_time;
	}
	fprintf(stderr, "CodyCam: probe %d frames last %lld us\n", count,
		static_cast<long long>(last));
	return count > 0 ? B_OK : B_ERROR;
}
