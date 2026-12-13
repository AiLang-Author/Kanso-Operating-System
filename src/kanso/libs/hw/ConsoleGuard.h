#pragma once

namespace kanso {

// Switches the active VT to KD_GRAPHICS and puts it back to KD_TEXT on
// destruction, atexit, SIGINT, SIGTERM, and SIGSEGV. The signal path is
// async-signal-safe (ioctl + _exit / raise only).
//
// Declare this after FBDevice so text mode is restored before the
// framebuffer mapping is dropped.
class ConsoleGuard {
public:
	ConsoleGuard();
	~ConsoleGuard();

	ConsoleGuard(const ConsoleGuard&) = delete;
	ConsoleGuard& operator=(const ConsoleGuard&) = delete;

	// Opens path (default /dev/tty0) with O_RDWR|O_NOCTTY|O_CLOEXEC.
	int Activate(const char* path = "/dev/tty0");
	// Uses an already-open VT fd. Does not close it.
	int ActivateFd(int fd);
	void Restore();

	bool Active() const { return active_; }

	// Puts this VT in VT_PROCESS mode. The kernel then asks before
	// switching away (SIGUSR1) and reports the return (SIGUSR2). Each
	// signal writes one byte to the returned pipe: 'r' release, 'a'
	// acquire. Returns the non-blocking read end, or -errno.
	int TakeSwitching();
	// Lets a pending switch away go ahead. Released() is true from here.
	int AllowRelease();
	// Confirms the switch back. Released() is false from here.
	int AckAcquire();
	// True while another VT owns the screen. Input is not ours then.
	static bool Released();

private:
	int FinishActivate(int fd, bool own);
	void UninstallHandlers();

	int fd_;
	bool own_;
	bool active_;
	int switchRead_;
	int switchWrite_;
};

}  // namespace kanso
