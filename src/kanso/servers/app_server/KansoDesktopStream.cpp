#include "KansoDesktopStream.h"

#include "../../libs/hw/ConsoleGuard.h"

#include <errno.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>


KansoDesktopStream::KansoDesktopStream(int screenWidth, int screenHeight)
	:
	fHardware(&fManager),
	fQuitFd(-1),
	fQuitting(false),
	fUsingProtocol(false)
{
	fQuitFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	fManager.Open("/dev/input");
	if (screenWidth > 0 && screenHeight > 0) {
		UpdateScreenBounds(BRect(0, 0, screenWidth - 1, screenHeight - 1));
	}
}


KansoDesktopStream::~KansoDesktopStream()
{
	if (fQuitFd >= 0)
		close(fQuitFd);
	while (!fInserted.IsEmpty())
		delete fInserted.NextMessage();
}


bool
KansoDesktopStream::IsValid()
{
	return fHardware.IsValid() || fProtocol.IsValid();
}


void
KansoDesktopStream::SendQuit()
{
	fQuitting = true;
	fHardware.SendQuit();
	fProtocol.SendQuit();
	if (fQuitFd >= 0) {
		uint64_t one = 1;
		ssize_t wrote = write(fQuitFd, &one, sizeof(one));
		(void)wrote;
	}
}


void
KansoDesktopStream::UpdateScreenBounds(BRect bounds)
{
	fHardware.UpdateScreenBounds(bounds);
	fProtocol.UpdateScreenBounds(bounds);
}


status_t
KansoDesktopStream::InsertEvent(BMessage* event)
{
	if (event == NULL)
		return B_BAD_VALUE;
	fInserted.AddMessage(event);
	return B_OK;
}


BMessage*
KansoDesktopStream::PeekLatestMouseMoved()
{
	if (fProtocol.HasClient())
		return fProtocol.PeekLatestMouseMoved();
	return fHardware.PeekLatestMouseMoved();
}


bool
KansoDesktopStream::GetNextEvent(BMessage** _event)
{
	if (_event == NULL)
		return false;

	for (;;) {
		if (fQuitting)
			return false;
		if (!fInserted.IsEmpty()) {
			*_event = fInserted.NextMessage();
			return true;
		}

		if (fProtocol.HasClient()) {
			if (!fUsingProtocol) {
				fUsingProtocol = true;
				fHardware.DiscardQueued();
			}
			if (fProtocol.Pop(_event)) {
				if (!DropWhileReleased(_event))
					return true;
				continue;
			}
		} else {
			fUsingProtocol = false;
			if (fHardware.Pop(_event)) {
				if (!DropWhileReleased(_event))
					return true;
				continue;
			}
		}

		pollfd fds[4];
		int count = 0;
		int quitIndex = -1;
		int listenIndex = -1;
		int connIndex = -1;
		int hwIndex = -1;
		if (fQuitFd >= 0) {
			quitIndex = count;
			fds[count].fd = fQuitFd;
			fds[count].events = POLLIN;
			fds[count].revents = 0;
			count++;
		}
		if (fProtocol.HasClient()) {
			connIndex = count;
			fds[count].fd = fProtocol.ConnFd();
			fds[count].events = POLLIN;
			fds[count].revents = 0;
			count++;
		} else {
			if (fProtocol.ListenFd() >= 0) {
				listenIndex = count;
				fds[count].fd = fProtocol.ListenFd();
				fds[count].events = POLLIN;
				fds[count].revents = 0;
				count++;
			}
			if (fHardware.ManagerFd() >= 0) {
				hwIndex = count;
				fds[count].fd = fHardware.ManagerFd();
				fds[count].events = POLLIN;
				fds[count].revents = 0;
				count++;
			}
		}
		if (count == 0)
			return false;

		int rc = poll(fds, count, -1);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (quitIndex >= 0 && (fds[quitIndex].revents & POLLIN) != 0)
			return false;
		if (listenIndex >= 0 && (fds[listenIndex].revents & POLLIN) != 0)
			fProtocol.Accept();
		if (connIndex >= 0 && (fds[connIndex].revents & (POLLIN | POLLHUP)) != 0)
			fProtocol.ReadPacket();
		if (hwIndex >= 0 && (fds[hwIndex].revents & POLLIN) != 0)
			fHardware.Drain();
	}
}


bool
KansoDesktopStream::DropWhileReleased(BMessage** _event)
{
	// Another VT has the screen: its keys and clicks are not for the desktop.
	if (!kanso::ConsoleGuard::Released())
		return false;
	delete *_event;
	*_event = NULL;
	return true;
}
