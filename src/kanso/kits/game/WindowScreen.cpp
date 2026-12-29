/*
 * Copyright 2002-2009, Haiku. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Kanso port: BWindowScreen implemented on BScreen::SetMode and
 * AS_DIRECT_SCREEN_LOCK. No accelerant clone; CardHookAt returns NULL.
 * The framebuffer pointer comes from BScreen's shared buffer when the
 * HW interface exposes one (KMS path).
 */

#include <game/WindowScreen.h>

#include <new>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>

#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <Application.h>
#include <Screen.h>

#include <AppServerLink.h>
#include <input_globals.h>
#include <InputServerTypes.h>
#include <InterfacePrivate.h>
#include <ServerProtocol.h>
#include <WindowPrivate.h>


using BPrivate::AppServerLink;


static int
open_fb_via_broker(const char* path)
{
	static const char kBrokerName[] = "kanso/init/devices";

	char request[96];
	int len = snprintf(request, sizeof(request), "OPEN w %s\n", path);
	if (len <= 0 || len > 63)
		return -1;

	int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (sock < 0)
		return -1;

	struct timeval tv = { 3, 0 };
	setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path + 1, kBrokerName, sizeof(kBrokerName) - 1);
	socklen_t addrLen = (socklen_t)(offsetof(struct sockaddr_un, sun_path)
		+ sizeof(kBrokerName));

	if (connect(sock, (struct sockaddr*)&addr, addrLen) != 0) {
		close(sock);
		return -1;
	}
	if (write(sock, request, (size_t)len) != len) {
		close(sock);
		return -1;
	}

	unsigned char reply[2] = { 0, 0 };
	struct iovec iov = { reply, sizeof(reply) };
	alignas(struct cmsghdr) char control[CMSG_SPACE(sizeof(int))];
	memset(control, 0, sizeof(control));
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);

	ssize_t got = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
	close(sock);
	if (got <= 0 || reply[0] != 'K')
		return -1;

	int fd = -1;
	for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != NULL;
			c = CMSG_NXTHDR(&msg, c)) {
		if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS
			&& c->cmsg_len >= CMSG_LEN(sizeof(int))) {
			memcpy(&fd, CMSG_DATA(c), sizeof(int));
		}
	}
	return fd;
}


BWindowScreen::BWindowScreen(const char* title, uint32 space, status_t* error,
		bool debugEnable)
	:
	BWindow(BScreen().Frame(), title, B_NO_BORDER_WINDOW_LOOK,
		kWindowScreenFeel, kWindowScreenFlag | B_NOT_MINIMIZABLE
			| B_NOT_CLOSABLE | B_NOT_ZOOMABLE | B_NOT_MOVABLE | B_NOT_RESIZABLE,
		B_CURRENT_WORKSPACE)
{
	uint32 attributes = 0;
	if (debugEnable)
		attributes |= B_ENABLE_DEBUGGER;

	status_t status = _InitData(space, attributes);
	if (error)
		*error = status;
}


BWindowScreen::BWindowScreen(const char* title, uint32 space,
		uint32 attributes, status_t* error)
	:
	BWindow(BScreen().Frame(), title, B_NO_BORDER_WINDOW_LOOK,
		kWindowScreenFeel, kWindowScreenFlag | B_NOT_MINIMIZABLE
			| B_NOT_CLOSABLE | B_NOT_ZOOMABLE | B_NOT_MOVABLE | B_NOT_RESIZABLE,
		B_CURRENT_WORKSPACE)
{
	status_t status = _InitData(space, attributes);
	if (error)
		*error = status;
}


BWindowScreen::~BWindowScreen()
{
	_DisposeData();
}


void
BWindowScreen::Quit(void)
{
	Disconnect();
	BWindow::Quit();
}


void
BWindowScreen::ScreenConnected(bool active)
{
}


void
BWindowScreen::Disconnect()
{
	if (fLockState == 1)
		_Deactivate();

	be_app->ShowCursor();
}


void
BWindowScreen::WindowActivated(bool active)
{
	fWindowState = active;
	if (active && fLockState == 0 && fWorkState)
		_Activate();
}


void
BWindowScreen::WorkspaceActivated(int32 workspace, bool state)
{
	fWorkState = state;

	if (state) {
		if (fLockState == 0 && fWindowState) {
			_Activate();
			if (!IsHidden()) {
				Activate(true);
				WindowActivated(true);
			}
		}
	} else if (fLockState)
		_Deactivate();
}


void
BWindowScreen::ScreenChanged(BRect screenFrame, color_space depth)
{
}


void
BWindowScreen::Hide()
{
	Disconnect();
	BWindow::Hide();
}


void
BWindowScreen::Show()
{
	BWindow::Show();
}


void
BWindowScreen::SetColorList(rgb_color* list, int32 firstIndex, int32 lastIndex)
{
	if (firstIndex < 0 || lastIndex > 255 || firstIndex > lastIndex)
		return;

	if (!Lock())
		return;

	for (int32 x = firstIndex; x <= lastIndex; x++)
		fPalette[x] = list[x - firstIndex];

	Unlock();
}


status_t
BWindowScreen::SetSpace(uint32 space)
{
	display_mode mode;
	status_t status = _GetModeFromSpace(space, &mode);
	if (status == B_OK)
		status = _AssertDisplayMode(&mode);

	return status;
}


bool
BWindowScreen::CanControlFrameBuffer()
{
	return (fCardInfo.flags & B_FRAME_BUFFER_CONTROL) != 0;
}


status_t
BWindowScreen::SetFrameBuffer(int32 width, int32 height)
{
	display_mode highMode = *fDisplayMode;
	highMode.flags |= B_SCROLL;

	highMode.virtual_height = (int16)height;
	highMode.virtual_width = (int16)width;

	display_mode lowMode = highMode;
	display_mode mode = highMode;

	BScreen screen(this);
	status_t status = screen.ProposeMode(&mode, &lowMode, &highMode);
	if (status == B_OK)
		status = _AssertDisplayMode(&mode);

	return status;
}


status_t
BWindowScreen::MoveDisplayArea(int32 x, int32 y)
{
	(void)x;
	(void)y;
	return B_UNSUPPORTED;
}


rgb_color*
BWindowScreen::ColorList()
{
	return fPalette;
}


frame_buffer_info*
BWindowScreen::FrameBufferInfo()
{
	return &fFrameBufferInfo;
}


graphics_card_hook
BWindowScreen::CardHookAt(int32 index)
{
	(void)index;
	return NULL;
}


graphics_card_info*
BWindowScreen::CardInfo()
{
	return &fCardInfo;
}


void
BWindowScreen::RegisterThread(thread_id thread)
{
	pthread_mutex_lock(&fDebugMutex);

	void* newList = realloc(fDebugThreads,
		(fDebugThreadCount + 1) * sizeof(thread_id));
	if (newList != NULL) {
		fDebugThreads = (thread_id*)newList;
		fDebugThreads[fDebugThreadCount] = thread;
		fDebugThreadCount++;
	}

	pthread_mutex_unlock(&fDebugMutex);
}


void
BWindowScreen::SuspensionHook(bool active)
{
}


void
BWindowScreen::Suspend(char* label)
{
	if (fDebugState) {
		fprintf(stderr, "## Debugger(\"%s\").", label);
		fprintf(stderr, " Press Alt-F%" B_PRId32 " or Cmd-F%" B_PRId32
			" to resume.\n", fWorkspaceIndex + 1, fWorkspaceIndex + 1);

		if (IsLocked())
			Unlock();

		activate_workspace(fDebugWorkspace);
		suspend_thread(find_thread(NULL));
		Lock();
	}
}


status_t
BWindowScreen::Perform(perform_code d, void* arg)
{
	return BWindow::Perform(d, arg);
}


void BWindowScreen::_ReservedWindowScreen1() {}
void BWindowScreen::_ReservedWindowScreen2() {}
void BWindowScreen::_ReservedWindowScreen3() {}
void BWindowScreen::_ReservedWindowScreen4() {}


status_t
BWindowScreen::_InitData(uint32 space, uint32 attributes)
{
	fDebugState = (attributes & B_ENABLE_DEBUGGER) != 0;
	fDebugThreadCount = 0;
	fDebugThreads = NULL;
	fDebugFirst = true;
	pthread_mutex_init(&fDebugMutex, NULL);

	fAttributes = attributes;
	fWorkspaceIndex = fDebugWorkspace = current_workspace();
	fLockState = 0;
	fWindowState = 0;
	fOriginalDisplayMode = NULL;
	fDisplayMode = NULL;
	fModeList = NULL;
	fModeCount = 0;
	fActivateState = false;
	fWorkState = false;
	fFbFd = -1;
	fFbMap = MAP_FAILED;
	fFbMapLen = 0;
	fFbStride = 0;
	fFbMapHint = 0;

	memset(&fCardInfo, 0, sizeof(fCardInfo));
	memset(&fFrameBufferInfo, 0, sizeof(fFrameBufferInfo));

	status_t status = B_ERROR;
	try {
		fOriginalDisplayMode = new display_mode;
		fDisplayMode = new display_mode;

		BScreen screen(this);
		status = screen.GetMode(fOriginalDisplayMode);
		if (status < B_OK)
			throw status;

		status = screen.GetModeList(&fModeList, &fModeCount);
		if (status < B_OK)
			throw status;

		status = _GetModeFromSpace(space, fDisplayMode);
		if (status < B_OK)
			throw status;

		if (screen.ColorMap() != NULL)
			memcpy(fPalette, screen.ColorMap()->color_list, sizeof(fPalette));
		else
			memset(fPalette, 0, sizeof(fPalette));

		fActivateState = false;
		fWorkState = true;

		status = B_OK;
	} catch (std::bad_alloc&) {
		status = B_NO_MEMORY;
	} catch (status_t error) {
		status = error;
	} catch (...) {
		status = B_ERROR;
	}

	if (status != B_OK)
		_DisposeData();

	return status;
}


void
BWindowScreen::_DisposeData()
{
	Disconnect();

	if (fFbMap != MAP_FAILED && fFbMap != NULL) {
		munmap(fFbMap, fFbMapLen);
		fFbMap = MAP_FAILED;
		fFbMapLen = 0;
	}
	if (fFbFd >= 0) {
		close(fFbFd);
		fFbFd = -1;
	}
	fCardInfo.frame_buffer = NULL;

	pthread_mutex_destroy(&fDebugMutex);

	if (fDebugState)
		activate_workspace(fDebugWorkspace);

	delete fDisplayMode;
	fDisplayMode = NULL;
	delete fOriginalDisplayMode;
	fOriginalDisplayMode = NULL;
	free(fModeList);
	fModeList = NULL;
	fModeCount = 0;
	free(fDebugThreads);
	fDebugThreads = NULL;

	fLockState = 0;
}


status_t
BWindowScreen::_LockScreen(bool lock)
{
	if (fActivateState == lock)
		return B_OK;

	AppServerLink link;

	link.StartMessage(AS_DIRECT_SCREEN_LOCK);
	link.Attach<bool>(lock);

	status_t status = B_ERROR;
	if (link.FlushWithReply(status) == B_OK && status == B_OK) {
		fActivateState = lock;
		if (lock) {
			int32 hasFd = 0;
			if (link.Read<int32>(&hasFd) == B_OK && hasFd != 0) {
				int fd = -1;
				if (link.ReadFile(&fd) == B_OK && fd >= 0) {
					if (fFbFd >= 0)
						close(fFbFd);
					fFbFd = fd;
				}
				int32 stride = 0, mapHint = 0;
				link.Read<int32>(&stride);
				link.Read<int32>(&mapHint);
				fFbStride = stride;
				fFbMapHint = mapHint;
			}
		}
	}

	return status;
}


status_t
BWindowScreen::_Activate()
{
	status_t status = _AssertDisplayMode(fDisplayMode);
	if (status < B_OK)
		return status;

	if (!fActivateState) {
		status = _LockScreen(true);
		if (status != B_OK)
			return status;
	}

	be_app->HideCursor();

	SetColorList(fPalette);

	status = _GetCardInfo();
	if (status != B_OK) {
		_LockScreen(false);
		return status;
	}

	if (fDebugState && !fDebugFirst) {
		SuspensionHook(true);
	} else {
		fDebugFirst = true;
		fLockState = 1;
		ScreenConnected(true);
	}

	return B_OK;
}


status_t
BWindowScreen::_Deactivate()
{
	if (fDebugState && !fDebugFirst)
		SuspensionHook(false);
	else
		ScreenConnected(false);

	fLockState = 0;

	if (fActivateState) {
		status_t status = _LockScreen(false);
		if (status != B_OK)
			return status;
	}

	_AssertDisplayMode(fOriginalDisplayMode);

	be_app->ShowCursor();

	return B_OK;
}


status_t
BWindowScreen::_GetCardInfo()
{
	BScreen screen(this);
	display_mode mode;
	status_t status = screen.GetMode(&mode);
	if (status < B_OK)
		return status;

	uint32 bitsPerPixel;
	switch (mode.space & 0x0fff) {
		case B_CMAP8:
			bitsPerPixel = 8;
			break;
		case B_RGB15:
			bitsPerPixel = 15;
			break;
		case B_RGB16:
			bitsPerPixel = 16;
			break;
		case B_RGB32:
			bitsPerPixel = 32;
			break;
		default:
			bitsPerPixel = 0;
			break;
	}

	fCardInfo.version = 2;
	fCardInfo.id = screen.ID().id;
	fCardInfo.bits_per_pixel = bitsPerPixel;
	fCardInfo.width = mode.virtual_width;
	fCardInfo.height = mode.virtual_height;

	if (mode.space & 0x10)
		memcpy(fCardInfo.rgba_order, "rgba", 4);
	else
		memcpy(fCardInfo.rgba_order, "bgra", 4);

	fCardInfo.flags = 0;
	if (mode.flags & B_SCROLL)
		fCardInfo.flags |= B_FRAME_BUFFER_CONTROL;
	if (mode.flags & B_PARALLEL_ACCESS)
		fCardInfo.flags |= B_PARALLEL_BUFFER_ACCESS;

	if (fFbMap != MAP_FAILED && fFbMap != NULL) {
		munmap(fFbMap, fFbMapLen);
		fFbMap = MAP_FAILED;
		fFbMapLen = 0;
	}

	fCardInfo.frame_buffer = NULL;
	fCardInfo.bytes_per_row = mode.virtual_width * (bitsPerPixel / 8);

	int fd = fFbFd;
	bool ownFd = false;
	if (fd < 0) {
		fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
		if (fd < 0)
			fd = open_fb_via_broker("/dev/fb0");
		ownFd = true;
	}
	if (fd >= 0) {
		struct fb_fix_screeninfo fix;
		memset(&fix, 0, sizeof(fix));
		bool haveFix = ioctl(fd, FBIOGET_FSCREENINFO, &fix) == 0
			&& fix.smem_len > 0 && fix.line_length > 0;
		size_t mapLen = 0;
		int32 stride = 0;
		if (haveFix) {
			mapLen = fix.smem_len;
			stride = (int32)fix.line_length;
		} else if (fFbStride > 0 && fFbMapHint > 0) {
			stride = fFbStride;
			mapLen = (size_t)fFbMapHint;
		}
		if (mapLen > 0 && stride > 0) {
			void* map = mmap(NULL, mapLen, PROT_READ | PROT_WRITE,
				MAP_SHARED, fd, 0);
			if (map != MAP_FAILED) {
				if (ownFd)
					fFbFd = fd;
				fFbMap = map;
				fFbMapLen = mapLen;
				fCardInfo.frame_buffer = map;
				fCardInfo.bytes_per_row = stride;
			} else if (ownFd) {
				close(fd);
			}
		} else if (ownFd) {
			close(fd);
		}
	}

	fFrameBufferInfo.bits_per_pixel = bitsPerPixel;
	fFrameBufferInfo.bytes_per_row = fCardInfo.bytes_per_row;
	fFrameBufferInfo.width = mode.virtual_width;
	fFrameBufferInfo.height = mode.virtual_height;
	fFrameBufferInfo.display_width = mode.timing.h_display;
	fFrameBufferInfo.display_height = mode.timing.v_display;
	fFrameBufferInfo.display_x = mode.h_display_start;
	fFrameBufferInfo.display_y = mode.v_display_start;

	return B_OK;
}


status_t
BWindowScreen::_GetModeFromSpace(uint32 space, display_mode* dmode)
{
	int32 width, height;
	uint32 colorSpace;
	if (!BPrivate::get_mode_parameter(space, width, height, colorSpace))
		return B_BAD_VALUE;

	for (uint32 i = 0; i < fModeCount; i++) {
		if (fModeList[i].space == colorSpace
			&& fModeList[i].virtual_width == width
			&& fModeList[i].virtual_height == height) {
			memcpy(dmode, &fModeList[i], sizeof(display_mode));
			return B_OK;
		}
	}

	return B_ERROR;
}


status_t
BWindowScreen::_AssertDisplayMode(display_mode* displayMode)
{
	BScreen screen(this);

	display_mode currentMode;
	status_t status = screen.GetMode(&currentMode);
	if (status != B_OK)
		return status;

	if (currentMode.virtual_height != displayMode->virtual_height
		|| currentMode.virtual_width != displayMode->virtual_width
		|| currentMode.space != displayMode->space
		|| currentMode.flags != displayMode->flags) {
		status = screen.SetMode(displayMode);
		if (status != B_OK) {
			fprintf(stderr, "BWindowScreen::_AssertDisplayMode: "
				"setting mode failed: %s\n", strerror(status));
			return status;
		}
	}

	memcpy(fDisplayMode, displayMode, sizeof(display_mode));
	return B_OK;
}
