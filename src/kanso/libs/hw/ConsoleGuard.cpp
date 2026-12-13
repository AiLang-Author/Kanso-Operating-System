#include "ConsoleGuard.h"
#include "DeviceBroker.h"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>

#include <atomic>

#include <fcntl.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace kanso {
namespace {

volatile sig_atomic_t g_ttyFd = -1;
// VT keyboard mode before we set K_OFF; -1 when we didn't change it.
volatile sig_atomic_t g_oldKbMode = -1;
// Write end of the switch pipe while the VT is in VT_PROCESS mode.
volatile sig_atomic_t g_switchWrite = -1;
std::atomic<bool> g_released(false);

const int kFatalSignals[] = { SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL };
const int kFatalCount = sizeof(kFatalSignals) / sizeof(kFatalSignals[0]);

struct sigaction g_oldInt;
struct sigaction g_oldTerm;
struct sigaction g_oldFatal[kFatalCount];
struct sigaction g_oldRelease;
struct sigaction g_oldAcquire;
bool g_handlers = false;
bool g_switchHandlers = false;

// Async-signal-safe: ioctl and tcflush only.
void RestoreText() {
	int fd = (int)g_ttyFd;
	if (fd < 0)
		return;
	if (g_switchWrite >= 0) {
		// A VT left in VT_PROCESS mode with nobody to answer would
		// refuse every later switch.
		struct vt_mode mode;
		memset(&mode, 0, sizeof(mode));
		mode.mode = VT_AUTO;
		ioctl(fd, VT_SETMODE, &mode);
		g_switchWrite = -1;
	}
	ioctl(fd, KDSETMODE, KD_TEXT);
	if (g_oldKbMode >= 0) {
		// Drop anything typed while the keyboard was off so the shell
		// doesn't run it.
		tcflush(fd, TCIFLUSH);
		ioctl(fd, KDSKBMODE, (int)g_oldKbMode);
		g_oldKbMode = -1;
	}
}

void OnTerm(int sig) {
	RestoreText();
	_exit(128 + sig);
}

void OnFatal(int sig) {
	RestoreText();
	raise(sig);
}

void OnSwitch(int sig) {
	int fd = (int)g_switchWrite;
	if (fd < 0)
		return;
	int saved = errno;
	char byte = sig == SIGUSR1 ? 'r' : 'a';
	ssize_t wrote = write(fd, &byte, 1);
	(void)wrote;
	errno = saved;
}

void OnExit() {
	RestoreText();
	g_ttyFd = -1;
}

void InstallHandlers() {
	if (g_handlers)
		return;
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = OnTerm;
	sigaction(SIGINT, &sa, &g_oldInt);
	sigaction(SIGTERM, &sa, &g_oldTerm);
	sa.sa_flags = SA_RESETHAND;
	sa.sa_handler = OnFatal;
	for (int i = 0; i < kFatalCount; i++)
		sigaction(kFatalSignals[i], &sa, &g_oldFatal[i]);
	atexit(OnExit);
	g_handlers = true;
}

void RemoveHandlers() {
	if (g_switchHandlers) {
		sigaction(SIGUSR1, &g_oldRelease, nullptr);
		sigaction(SIGUSR2, &g_oldAcquire, nullptr);
		g_switchHandlers = false;
	}
	if (!g_handlers)
		return;
	sigaction(SIGINT, &g_oldInt, nullptr);
	sigaction(SIGTERM, &g_oldTerm, nullptr);
	for (int i = 0; i < kFatalCount; i++)
		sigaction(kFatalSignals[i], &g_oldFatal[i], nullptr);
	g_handlers = false;
}

}  // namespace

ConsoleGuard::ConsoleGuard()
	: fd_(-1),
	  own_(false),
	  active_(false),
	  switchRead_(-1),
	  switchWrite_(-1) {
}

ConsoleGuard::~ConsoleGuard() {
	Restore();
	RemoveHandlers();
	if (g_ttyFd == fd_)
		g_ttyFd = -1;
	if (own_ && fd_ >= 0)
		::close(fd_);
	if (switchRead_ >= 0)
		::close(switchRead_);
	if (switchWrite_ >= 0)
		::close(switchWrite_);
	switchRead_ = -1;
	switchWrite_ = -1;
	fd_ = -1;
	own_ = false;
}

int ConsoleGuard::Activate(const char* path) {
	if (path == nullptr || path[0] == '\0')
		path = "/dev/tty0";
	int fd = OpenDevice(path, O_RDWR);
	if (fd < 0)
		return fd;
	if (geteuid() != 0) {
		// Console mode and switch control need the VT to be our
		// controlling terminal when we are not root. setsid fails only
		// when we already lead a session, which is fine.
		setsid();
		if (ioctl(fd, TIOCSCTTY, 0) != 0) {
			int err = -errno;
			::close(fd);
			return err;
		}
	}
	int rc = FinishActivate(fd, true);
	if (rc != 0)
		::close(fd);
	return rc;
}

int ConsoleGuard::ActivateFd(int fd) {
	if (fd < 0)
		return -EBADF;
	return FinishActivate(fd, false);
}

int ConsoleGuard::FinishActivate(int fd, bool own) {
	if (active_)
		return -EBUSY;
	if (ioctl(fd, KDSETMODE, KD_GRAPHICS) < 0)
		return -errno;
	// Stop the VT from turning keystrokes into tty input; we read evdev.
	int kbMode;
	if (ioctl(fd, KDGKBMODE, &kbMode) == 0 && ioctl(fd, KDSKBMODE, K_OFF) == 0)
		g_oldKbMode = kbMode;
	fd_ = fd;
	own_ = own;
	active_ = true;
	g_ttyFd = fd;
	InstallHandlers();
	return 0;
}

void ConsoleGuard::Restore() {
	if (!active_)
		return;
	if (fd_ >= 0 && g_ttyFd == fd_)
		RestoreText();
	else if (fd_ >= 0)
		ioctl(fd_, KDSETMODE, KD_TEXT);
	active_ = false;
	g_released.store(false);
}

int ConsoleGuard::TakeSwitching() {
	if (!active_ || fd_ < 0)
		return -EBADF;
	if (switchRead_ >= 0)
		return switchRead_;
	int fds[2];
	if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0)
		return -errno;
	switchRead_ = fds[0];
	switchWrite_ = fds[1];
	g_switchWrite = switchWrite_;

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = SA_RESTART;
	sa.sa_handler = OnSwitch;
	sigaction(SIGUSR1, &sa, &g_oldRelease);
	sigaction(SIGUSR2, &sa, &g_oldAcquire);
	g_switchHandlers = true;

	struct vt_mode mode;
	memset(&mode, 0, sizeof(mode));
	mode.mode = VT_PROCESS;
	mode.relsig = SIGUSR1;
	mode.acqsig = SIGUSR2;
	if (ioctl(fd_, VT_SETMODE, &mode) != 0) {
		int rc = -errno;
		g_switchWrite = -1;
		sigaction(SIGUSR1, &g_oldRelease, nullptr);
		sigaction(SIGUSR2, &g_oldAcquire, nullptr);
		g_switchHandlers = false;
		::close(switchRead_);
		::close(switchWrite_);
		switchRead_ = -1;
		switchWrite_ = -1;
		return rc;
	}
	return switchRead_;
}

int ConsoleGuard::AllowRelease() {
	if (fd_ < 0)
		return -EBADF;
	g_released.store(true);
	if (ioctl(fd_, VT_RELDISP, 1) != 0)
		return -errno;
	return 0;
}

int ConsoleGuard::AckAcquire() {
	if (fd_ < 0)
		return -EBADF;
	int rc = 0;
	if (ioctl(fd_, VT_RELDISP, VT_ACKACQ) != 0)
		rc = -errno;
	g_released.store(false);
	return rc;
}

bool ConsoleGuard::Released() {
	return g_released.load();
}

}  // namespace kanso
