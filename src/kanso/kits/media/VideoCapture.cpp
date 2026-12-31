/*
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT License.
 *
 * BVideoCapture: camera capture through the camera service.
 */


#include <VideoCapture.h>

#include <Autolock.h>

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dirent.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <OS.h>

#include <new>

#include "RingFormat.h"
#include "ServiceFd.h"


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


}  // anonymous namespace


BVideoCapture::BVideoCapture(const char* name)
	:
	fInitErr(B_OK),
	fCameraFd(-1),
	fMemfd(-1),
	fEventfd(-1),
	fRingMap(MAP_FAILED),
	fRingSize(0),
	fReaderThread(-1),
	fRunning(false),
	fFrameHook(NULL),
	fFrameCookie(NULL),
	fCurrentFrame(NULL),
	fCurrentTimestamp(0),
	fFrameLock("BVideoCapture lock")
{
	memset(&fFormat, 0, sizeof(fFormat));
	fName[0] = '\0';
	fAudioSource[0] = '\0';
	if (name != NULL)
		strlcpy(fName, name, sizeof(fName));
}


BVideoCapture::~BVideoCapture()
{
	Close();
}


status_t
BVideoCapture::InitCheck() const
{
	return fInitErr;
}


status_t
BVideoCapture::ListSources(BObjectList<video_capture_info, true>& into)
{
	int fd = kanso::media::service_connect_system("media_camera");
	if (fd < 0)
		return B_NAME_NOT_FOUND;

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
	if (memfd >= 0) close(memfd);
	if (eventfd >= 0) close(eventfd);
	close(fd);

	video_capture_info* current = NULL;
	const char* line = reply;
	while (line != NULL && *line != '\0') {
		const char* eol = strchr(line, '\n');
		size_t len = eol != NULL ? (size_t)(eol - line) : strlen(line);

		if (strncmp(line, "DEV ", 4) == 0 && len > 4) {
			current = new video_capture_info();
			const char* p = line + 4;
			const char* space = (const char*)memchr(p, ' ', len - 4);
			if (space != NULL) {
				size_t idLen = space - p;
				if (idLen >= sizeof(current->id))
					idLen = sizeof(current->id) - 1;
				memcpy(current->id, p, idLen);
				current->id[idLen] = '\0';

				const char* nameStart = space + 1;
				size_t nameLen = len - (nameStart - line);
				if (nameLen >= sizeof(current->name))
					nameLen = sizeof(current->name) - 1;
				memcpy(current->name, nameStart, nameLen);
				current->name[nameLen] = '\0';
			} else {
				size_t idLen = len - 4;
				if (idLen >= sizeof(current->id))
					idLen = sizeof(current->id) - 1;
				memcpy(current->id, p, idLen);
				current->id[idLen] = '\0';
			}
			into.AddItem(current);
		} else if (strncmp(line, "MODE ", 5) == 0 && current != NULL) {
			char modeId[64], fourcc[8];
			unsigned w, h, fps;
			if (sscanf(line, "MODE %63s %7s %u %u %u",
					modeId, fourcc, &w, &h, &fps) == 5
				&& strcmp(modeId, current->id) == 0) {
				video_capture_mode* mode = new video_capture_mode();
				mode->width = w;
				mode->height = h;
				mode->fps = fps;
				strlcpy(mode->fourcc, fourcc, sizeof(mode->fourcc));
				current->modes.AddItem(mode);
			}
		} else if (strncmp(line, "END", 3) == 0) {
			break;
		}

		line = eol != NULL ? eol + 1 : NULL;
	}

	return B_OK;
}


status_t
BVideoCapture::Open(const char* deviceId, uint32 width, uint32 height,
	uint32 fps)
{
	if (fCameraFd >= 0)
		Close();

	int fd = kanso::media::service_connect_system("media_camera");
	if (fd < 0) {
		fInitErr = B_NAME_NOT_FOUND;
		return fInitErr;
	}

	char request[160];
	snprintf(request, sizeof(request), "OPEN %s %u %u %u\n",
		deviceId, width, height, fps);

	if (!send_line(fd, request)) {
		close(fd);
		fInitErr = B_ERROR;
		return fInitErr;
	}

	char reply[1024];
	size_t got = 0;
	int memfd = -1;
	int eventfd = -1;
	if (!recv_reply(fd, reply, sizeof(reply), &got, &memfd, &eventfd)) {
		close(fd);
		fInitErr = B_ERROR;
		return fInitErr;
	}

	unsigned rw = 0, rh = 0, rfps = 0, rslots = 0;
	if (strncmp(reply, "OK ", 3) != 0 || memfd < 0 || eventfd < 0
		|| sscanf(reply, "OK %u %u %u %u", &rw, &rh, &rfps, &rslots) != 4
		|| rw < 2 || rh < 2 || rslots == 0) {
		fprintf(stderr, "BVideoCapture: open: %s", reply);
		if (memfd >= 0) close(memfd);
		if (eventfd >= 0) close(eventfd);
		close(fd);
		fInitErr = B_NOT_ALLOWED;
		return fInitErr;
	}

	struct stat st;
	if (fstat(memfd, &st) != 0) {
		close(memfd);
		close(eventfd);
		close(fd);
		fInitErr = B_ERROR;
		return fInitErr;
	}

	void* map = mmap(NULL, static_cast<size_t>(st.st_size), PROT_READ,
		MAP_SHARED, memfd, 0);
	if (map == MAP_FAILED) {
		close(memfd);
		close(eventfd);
		close(fd);
		fInitErr = B_NO_MEMORY;
		return fInitErr;
	}

	fCameraFd = fd;
	fMemfd = memfd;
	fEventfd = eventfd;
	fRingMap = map;
	fRingSize = static_cast<size_t>(st.st_size);

	fFormat.width = rw;
	fFormat.height = rh;
	fFormat.fps = rfps;
	fFormat.pixelFormat = B_RGB32;

	delete fCurrentFrame;
	fCurrentFrame = new(std::nothrow) BBitmap(BRect(0, 0, rw - 1, rh - 1),
		B_RGB32, false, false);
	if (fCurrentFrame == NULL || fCurrentFrame->InitCheck() != B_OK
		|| fCurrentFrame->Bits() == NULL) {
		Close();
		fInitErr = B_NO_MEMORY;
		return fInitErr;
	}

	_FindAudioSource(deviceId, fAudioSource, sizeof(fAudioSource));

	fInitErr = B_OK;
	return B_OK;
}


void
BVideoCapture::Close()
{
	Stop();

	if (fRingMap != MAP_FAILED && fRingMap != NULL) {
		munmap(fRingMap, fRingSize);
		fRingMap = MAP_FAILED;
	}
	if (fMemfd >= 0) {
		close(fMemfd);
		fMemfd = -1;
	}
	if (fEventfd >= 0) {
		close(fEventfd);
		fEventfd = -1;
	}
	if (fCameraFd >= 0) {
		send_line(fCameraFd, "CLOSE\n");
		close(fCameraFd);
		fCameraFd = -1;
	}

	delete fCurrentFrame;
	fCurrentFrame = NULL;
	fCurrentTimestamp = 0;

	memset(&fFormat, 0, sizeof(fFormat));
	fAudioSource[0] = '\0';
}


bool
BVideoCapture::IsOpen() const
{
	return fCameraFd >= 0;
}


status_t
BVideoCapture::Start()
{
	if (fCameraFd < 0)
		return B_NO_INIT;
	if (fRunning)
		return B_OK;

	fRunning = true;
	fReaderThread = spawn_thread(_ReaderEntry, fName[0] != '\0'
		? fName : "BVideoCapture", B_DISPLAY_PRIORITY, this);
	if (fReaderThread < 0) {
		fRunning = false;
		return B_ERROR;
	}
	resume_thread(fReaderThread);
	return B_OK;
}


status_t
BVideoCapture::Stop()
{
	if (!fRunning)
		return B_OK;

	fRunning = false;
	if (fReaderThread >= 0) {
		status_t dummy;
		wait_for_thread(fReaderThread, &dummy);
		fReaderThread = -1;
	}
	return B_OK;
}


bool
BVideoCapture::IsRunning() const
{
	return fRunning;
}


void
BVideoCapture::SetFrameHook(FrameHook hook, void* cookie)
{
	fFrameHook = hook;
	fFrameCookie = cookie;
}


status_t
BVideoCapture::CurrentFrame(BBitmap* into, bigtime_t* timestamp)
{
	if (into == NULL)
		return B_BAD_VALUE;
	if (fCurrentFrame == NULL)
		return B_NO_INIT;

	BAutolock lock(fFrameLock);
	if (!lock.IsLocked())
		return B_ERROR;

	if (fCurrentTimestamp == 0)
		return B_WOULD_BLOCK;
	if (into->Bits() == NULL
		|| into->BitsLength() < fCurrentFrame->BitsLength()) {
		return B_BAD_VALUE;
	}

	memcpy(into->Bits(), fCurrentFrame->Bits(), fCurrentFrame->BitsLength());
	if (timestamp != NULL)
		*timestamp = fCurrentTimestamp;
	return B_OK;
}


const video_capture_format&
BVideoCapture::Format() const
{
	return fFormat;
}


const char*
BVideoCapture::AudioSource() const
{
	return fAudioSource[0] != '\0' ? fAudioSource : NULL;
}


status_t
BVideoCapture::_ReaderEntry(void* data)
{
	((BVideoCapture*)data)->_ReaderLoop();
	return B_OK;
}


void
BVideoCapture::_ReaderLoop()
{
	kanso::camera::CameraRingHeader* header =
		static_cast<kanso::camera::CameraRingHeader*>(fRingMap);

	uint32_t seen = 0;

	while (fRunning) {
		pollfd pfd;
		pfd.fd = fEventfd;
		pfd.events = POLLIN;
		if (poll(&pfd, 1, 200) <= 0)
			continue;

		uint64_t kicks = 0;
		if (read(fEventfd, &kicks, sizeof(kicks)) < 0 && errno != EAGAIN)
			break;

		if (header->magic != kanso::camera::kRingMagic)
			continue;

		uint32_t index = __atomic_load_n(&header->write_index,
			__ATOMIC_ACQUIRE);
		if (index == 0 || index == seen)
			continue;

		uint32_t slot = (index - 1) % header->slot_count;
		const uint8_t* base = static_cast<const uint8_t*>(fRingMap);
		const uint8_t* picture = base + sizeof(*header)
			+ static_cast<size_t>(slot) * header->slot_bytes;

		bigtime_t ts = static_cast<bigtime_t>(header->mono_ns[slot] / 1000);

		{
			BAutolock lock(fFrameLock);
			_I420ToRGB32(picture, (uint8*)fCurrentFrame->Bits(),
				fFormat.width, fFormat.height, header->stride);
			fCurrentTimestamp = ts;
		}

		if (fFrameHook != NULL)
			fFrameHook(fFrameCookie, fCurrentFrame, ts);

		seen = index;
	}
}


void
BVideoCapture::_I420ToRGB32(const uint8* src, uint8* dst,
	uint32 width, uint32 height, uint32 stride)
{
	const uint8* yPlane = src;
	const uint8* uPlane = src + stride * height;
	const uint8* vPlane = uPlane + (stride / 2) * (height / 2);
	uint32 uvStride = stride / 2;

	for (uint32 y = 0; y < height; y++) {
		const uint8* yRow = yPlane + y * stride;
		const uint8* uRow = uPlane + (y / 2) * uvStride;
		const uint8* vRow = vPlane + (y / 2) * uvStride;
		uint8* out = dst + y * width * 4;

		for (uint32 x = 0; x < width; x++) {
			int Y = yRow[x];
			int U = uRow[x / 2] - 128;
			int V = vRow[x / 2] - 128;

			int r = Y + ((V * 1436) >> 10);
			int g = Y - ((U * 352 + V * 731) >> 10);
			int b = Y + ((U * 1815) >> 10);

			if (r < 0) r = 0; else if (r > 255) r = 255;
			if (g < 0) g = 0; else if (g > 255) g = 255;
			if (b < 0) b = 0; else if (b > 255) b = 255;

			// B_RGB32: BGRA
			out[0] = b;
			out[1] = g;
			out[2] = r;
			out[3] = 255;
			out += 4;
		}
	}
}


status_t
BVideoCapture::_FindAudioSource(const char* deviceId, char* outName,
	size_t nameSize)
{
	outName[0] = '\0';

	// The camera device ID is the V4L2 node name (e.g., "video0").
	// Find the USB device that owns it, then look for a PipeWire
	// audio source from the same USB device.

	// Step 1: resolve /dev/videoN → sysfs path → USB device
	char sysPath[256];
	snprintf(sysPath, sizeof(sysPath), "/sys/class/video4linux/%s/device",
		deviceId);
	char usbPath[PATH_MAX];
	ssize_t len = readlink(sysPath, usbPath, sizeof(usbPath) - 1);
	if (len <= 0)
		return B_ENTRY_NOT_FOUND;
	usbPath[len] = '\0';

	// Walk up to the USB device level (look for idVendor)
	char fullPath[PATH_MAX];
	snprintf(fullPath, sizeof(fullPath), "/sys/class/video4linux/%s/device/%s",
		deviceId, usbPath);
	char* resolved = realpath(fullPath, NULL);
	if (resolved == NULL)
		return B_ENTRY_NOT_FOUND;

	// Walk up directories until we find idVendor
	char usbDevPath[PATH_MAX];
	strlcpy(usbDevPath, resolved, sizeof(usbDevPath));
	free(resolved);

	for (int i = 0; i < 5; i++) {
		char vendorFile[PATH_MAX];
		snprintf(vendorFile, sizeof(vendorFile), "%s/idVendor", usbDevPath);
		if (access(vendorFile, R_OK) == 0)
			break;
		char* slash = strrchr(usbDevPath, '/');
		if (slash == NULL || slash == usbDevPath)
			return B_ENTRY_NOT_FOUND;
		*slash = '\0';
	}

	// Read the USB bus path identifier (e.g., "1-2")
	char* usbBusId = strrchr(usbDevPath, '/');
	if (usbBusId == NULL)
		return B_ENTRY_NOT_FOUND;
	usbBusId++;

	// Step 2: find PipeWire audio source from the same USB device
	// Parse pw-cli ls Node and match by looking for the USB bus path
	// in the node properties
	FILE* pipe = popen("pw-cli ls Node 2>/dev/null", "r");
	if (pipe == NULL)
		return B_ERROR;

	char line[512];
	char nodeName[128] = {};
	char mediaClass[64] = {};
	char deviceBus[256] = {};
	bool found = false;

	while (fgets(line, sizeof(line), pipe) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';

		int nodeId = -1;
		if (sscanf(line, "\tid %d, type", &nodeId) == 1) {
			if (!found && nodeName[0] != '\0'
				&& strcmp(mediaClass, "Audio/Source") == 0
				&& strstr(deviceBus, usbBusId) != NULL) {
				strlcpy(outName, nodeName, nameSize);
				found = true;
			}
			nodeName[0] = '\0';
			mediaClass[0] = '\0';
			deviceBus[0] = '\0';
			continue;
		}

		const char* p = line;
		while (*p == ' ' || *p == '\t')
			p++;

		const char* eq = strstr(p, " = ");
		if (eq == NULL)
			continue;

		size_t keyLen = eq - p;
		const char* val = eq + 3;
		char value[256];
		if (val[0] == '"') {
			val++;
			const char* end = strrchr(val, '"');
			if (end != NULL) {
				size_t vLen = end - val;
				if (vLen >= sizeof(value)) vLen = sizeof(value) - 1;
				memcpy(value, val, vLen);
				value[vLen] = '\0';
			} else {
				strlcpy(value, val, sizeof(value));
			}
		} else {
			strlcpy(value, val, sizeof(value));
		}

		if (keyLen == 9 && strncmp(p, "node.name", 9) == 0)
			strlcpy(nodeName, value, sizeof(nodeName));
		else if (keyLen == 11 && strncmp(p, "media.class", 11) == 0)
			strlcpy(mediaClass, value, sizeof(mediaClass));
		else if (keyLen == 15 && strncmp(p, "object.path", 11) == 0)
			strlcpy(deviceBus, value, sizeof(deviceBus));
		else if (keyLen == 20 && strncmp(p, "api.alsa.path", 13) == 0)
			strlcpy(deviceBus, value, sizeof(deviceBus));
		else if (strstr(p, "device.bus") != NULL || strstr(p, "alsa.card") != NULL)
			strlcpy(deviceBus, value, sizeof(deviceBus));
	}

	if (!found && nodeName[0] != '\0'
		&& strcmp(mediaClass, "Audio/Source") == 0
		&& strstr(deviceBus, usbBusId) != NULL) {
		strlcpy(outName, nodeName, nameSize);
		found = true;
	}

	pclose(pipe);
	return found ? B_OK : B_ENTRY_NOT_FOUND;
}
