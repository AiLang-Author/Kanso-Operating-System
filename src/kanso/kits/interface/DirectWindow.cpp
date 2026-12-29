/*
 * Copyright 2003-2009 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Kanso port: wired to app_server's DirectWindowInfo for real
 * framebuffer access via shared memory areas.
 */

#include <DirectWindow.h>

#include <stdio.h>
#include <string.h>

#include <Screen.h>

#include <AppServerLink.h>
#include <DirectWindowPrivate.h>
#include <ServerProtocol.h>


enum dw_status_bits {
	DW_STATUS_AREA_CLONED	 = 0x1,
	DW_STATUS_THREAD_STARTED = 0x2
};


BDirectWindow::BDirectWindow(BRect frame, const char* title, window_type type,
		uint32 flags, uint32 workspace)
	:
	BWindow(frame, title, type, flags, workspace)
{
	_InitData();
}


BDirectWindow::BDirectWindow(BRect frame, const char* title, window_look look,
		window_feel feel, uint32 flags, uint32 workspace)
	:
	BWindow(frame, title, look, feel, flags, workspace)
{
	_InitData();
}


BDirectWindow::~BDirectWindow()
{
	_DisposeData();
}


void
BDirectWindow::Quit()
{
	BWindow::Quit();
}


void
BDirectWindow::DispatchMessage(BMessage* message, BHandler* handler)
{
	BWindow::DispatchMessage(message, handler);
}


void
BDirectWindow::MessageReceived(BMessage* message)
{
	BWindow::MessageReceived(message);
}


void
BDirectWindow::FrameMoved(BPoint newPosition)
{
	BWindow::FrameMoved(newPosition);
}


void
BDirectWindow::FrameResized(float newWidth, float newHeight)
{
	BWindow::FrameResized(newWidth, newHeight);
}


void
BDirectWindow::WorkspacesChanged(uint32 oldWorkspaces, uint32 newWorkspaces)
{
	BWindow::WorkspacesChanged(oldWorkspaces, newWorkspaces);
}


void
BDirectWindow::WorkspaceActivated(int32 workspaceIndex, bool state)
{
	BWindow::WorkspaceActivated(workspaceIndex, state);
}


void
BDirectWindow::Minimize(bool minimize)
{
	BWindow::Minimize(minimize);
}


void
BDirectWindow::Zoom(BPoint recPosition, float recWidth, float recHeight)
{
	BWindow::Zoom(recPosition, recWidth, recHeight);
}


void
BDirectWindow::ScreenChanged(BRect screenFrame, color_space depth)
{
	BWindow::ScreenChanged(screenFrame, depth);
}


void
BDirectWindow::MenusBeginning()
{
	BWindow::MenusBeginning();
}


void
BDirectWindow::MenusEnded()
{
	BWindow::MenusEnded();
}


void
BDirectWindow::WindowActivated(bool state)
{
	BWindow::WindowActivated(state);
}


void
BDirectWindow::Show()
{
	BWindow::Show();
}


void
BDirectWindow::Hide()
{
	BWindow::Hide();
}


BHandler*
BDirectWindow::ResolveSpecifier(BMessage* message, int32 index,
	BMessage* specifier, int32 what, const char* property)
{
	return BWindow::ResolveSpecifier(message, index, specifier, what, property);
}


status_t
BDirectWindow::GetSupportedSuites(BMessage* data)
{
	return BWindow::GetSupportedSuites(data);
}


status_t
BDirectWindow::Perform(perform_code code, void* arg)
{
	return BWindow::Perform(code, arg);
}


status_t
BDirectWindow::Archive(BMessage* data, bool deep) const
{
	return BWindow::Archive(data, deep);
}


void
BDirectWindow::DirectConnected(direct_buffer_info* info)
{
	(void)info;
}


status_t
BDirectWindow::GetClippingRegion(BRegion* region, BPoint* origin) const
{
	if (region == NULL)
		return B_BAD_VALUE;

	if (fBufferDesc == NULL)
		return B_ERROR;

	if (!_LockDirect())
		return B_ERROR;

	if (!fInDirectConnected) {
		_UnlockDirect();
		return B_ERROR;
	}

	int32 originX = 0;
	int32 originY = 0;
	if (origin != NULL) {
		originX = (int32)origin->x;
		originY = (int32)origin->y;
	}

	region->MakeEmpty();
	for (uint32 i = 0; i < fBufferDesc->clip_list_count; i++) {
		clipping_rect r = fBufferDesc->clip_list[i];
		r.left -= originX;
		r.top -= originY;
		r.right -= originX;
		r.bottom -= originY;
		region->Include(BRect(r.left, r.top, r.right, r.bottom));
	}

	_UnlockDirect();
	return B_OK;
}


status_t
BDirectWindow::SetFullScreen(bool enable)
{
	if (fIsFullScreen == enable)
		return B_OK;

	status_t status = B_ERROR;
	if (Lock()) {
		fLink->StartMessage(AS_DIRECT_WINDOW_SET_FULLSCREEN);
		fLink->Attach<bool>(enable);

		if (fLink->FlushWithReply(status) == B_OK && status == B_OK)
			fIsFullScreen = enable;
		Unlock();
	}
	return status;
}


bool
BDirectWindow::IsFullScreen() const
{
	return fIsFullScreen;
}


bool
BDirectWindow::SupportsWindowMode(screen_id id)
{
	display_mode mode;
	status_t status = BScreen(id).GetMode(&mode);
	if (status == B_OK)
		return (mode.flags & B_PARALLEL_ACCESS) != 0;

	return false;
}


void BDirectWindow::_ReservedDirectWindow1() {}
void BDirectWindow::_ReservedDirectWindow2() {}
void BDirectWindow::_ReservedDirectWindow3() {}
void BDirectWindow::_ReservedDirectWindow4() {}


void
BDirectWindow::task_looper()
{
	BWindow::task_looper();
}


BMessage*
BDirectWindow::ConvertToMessage(void* raw, int32 code)
{
	return BWindow::ConvertToMessage(raw, code);
}


int32
BDirectWindow::_daemon_thread(void* arg)
{
	return static_cast<BDirectWindow*>(arg)->_DirectDaemon();
}


int32
BDirectWindow::_DirectDaemon()
{
	while (!fDaemonKiller) {
		status_t status;
		do {
			status = acquire_sem(fDisableSem);
		} while (status == B_INTERRUPTED);

		if (status != B_OK)
			return -1;

		if (_LockDirect()) {
			if ((fBufferDesc->buffer_state & B_DIRECT_MODE_MASK)
					== B_DIRECT_START)
				fConnectionEnable = true;

			if (fBufferDesc->bits == NULL && fBufferDesc->bits_area >= 0) {
				if (fSourceClonedArea >= 0) {
					delete_area(fSourceClonedArea);
					fSourceClonedArea = -1;
				}
				void* base = NULL;
				fSourceClonedArea = clone_area("direct_bits",
					&base, B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA,
					fBufferDesc->bits_area);
				if (fSourceClonedArea >= 0) {
					fBufferDesc->bits = base;
					fSourceBitsArea = fBufferDesc->bits_area;
				} else {
					_UnlockDirect();
					return -1;
				}
			}

			fInDirectConnected = true;
			DirectConnected(fBufferDesc);
			fInDirectConnected = false;

			if ((fBufferDesc->buffer_state & B_DIRECT_MODE_MASK)
					== B_DIRECT_STOP)
				fConnectionEnable = false;

			_UnlockDirect();
		}

		if ((status = release_sem(fDisableSemAck)) != B_OK)
			return -1;
	}

	return 0;
}


bool
BDirectWindow::_LockDirect() const
{
	return true;
}


void
BDirectWindow::_UnlockDirect() const
{
}


void
BDirectWindow::_InitData()
{
	fConnectionEnable = false;
	fIsFullScreen = false;
	fInDirectConnected = false;
	fDaemonKiller = false;
	fInitStatus = 0;
	fBufferDesc = NULL;
	fSourceDirectArea = -1;
	fClonedDirectArea = -1;
	fSourceBitsArea = -1;
	fSourceClonedArea = -1;
	fDirectDaemonId = -1;
	fDisableSem = -1;
	fDisableSemAck = -1;

	status_t status = B_ERROR;
	struct direct_window_sync_data syncData;

	fLink->StartMessage(AS_DIRECT_WINDOW_GET_SYNC_DATA);
	if (fLink->FlushWithReply(status) == B_OK && status == B_OK)
		fLink->Read<direct_window_sync_data>(&syncData);

	if (status != B_OK)
		return;

	fSourceDirectArea = syncData.area;
	fDisableSem = syncData.disable_sem;
	fDisableSemAck = syncData.disable_sem_ack;

	fClonedDirectArea = clone_area("cloned direct area",
		(void**)&fBufferDesc, B_ANY_ADDRESS,
		B_READ_AREA | B_WRITE_AREA, fSourceDirectArea);

	if (fClonedDirectArea < 0)
		return;

	fInitStatus |= DW_STATUS_AREA_CLONED;

	fDirectDaemonId = spawn_thread(_daemon_thread, "direct daemon",
		B_DISPLAY_PRIORITY, this);

	if (fDirectDaemonId > 0) {
		if (resume_thread(fDirectDaemonId) == B_OK)
			fInitStatus |= DW_STATUS_THREAD_STARTED;
		else
			kill_thread(fDirectDaemonId);
	}
}


void
BDirectWindow::_DisposeData()
{
	while (fConnectionEnable)
		snooze(50000);

	if (fInitStatus & DW_STATUS_THREAD_STARTED) {
		fDaemonKiller = true;
		delete_sem(fDisableSem);
		status_t retVal;
		wait_for_thread(fDirectDaemonId, &retVal);
	}

	if (fSourceClonedArea >= 0)
		delete_area(fSourceClonedArea);

	if (fInitStatus & DW_STATUS_AREA_CLONED)
		delete_area(fClonedDirectArea);
}
