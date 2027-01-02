#include "FenceRefresh.h"

#include <chrono>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>


FenceRefresh::~FenceRefresh()
{
	{
		std::lock_guard<std::mutex> guard(fLock);
		fStop = true;
	}
	fWake.notify_all();
	if (fThread.joinable())
		fThread.join();
}


void
FenceRefresh::Ask()
{
	std::lock_guard<std::mutex> guard(fLock);
	fAsked = true;
	if (!fThread.joinable())
		fThread = std::thread(&FenceRefresh::Work, this);
	fWake.notify_all();
}


void
FenceRefresh::Work()
{
	const char* program = getenv("KANSO_JAILD_BIN");
	if (program == NULL || program[0] == '\0')
		program = "/usr/lib/kanso/kanso-jaild";
	std::unique_lock<std::mutex> guard(fLock);
	while (!fStop) {
		if (!fAsked) {
			fWake.wait(guard);
			continue;
		}
		/* An address, its route and its name servers come one by one. */
		fWake.wait_for(guard, std::chrono::milliseconds(50),
			[this]() { return fStop; });
		if (fStop)
			return;
		fAsked = false;
		guard.unlock();
		if (access(program, X_OK) == 0) {
			pid_t pid = fork();
			if (pid == 0) {
				execl(program, "kanso-jaild", "--fence", (char*)NULL);
				_exit(127);
			}
			int status = -1;
			/* It takes a few milliseconds. One that hangs must not keep this
			   server from ever loading the fence again, or from ending. */
			for (int i = 0; pid > 0 && waitpid(pid, &status, WNOHANG) == 0;
					i++) {
				if (i == 500)
					kill(pid, SIGKILL);
				usleep(10000);
			}
			if (pid < 0 || status != 0)
				fprintf(stderr, "net_server: the jails' fence was not "
					"loaded again\n");
		}
		guard.lock();
	}
}
