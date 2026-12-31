/*
 * net_server process. AOS Init starts it with KANSO_NET_SERVER_CONFIGURE=1
 * because the init namespace matches pid 1. Without that variable, Run()
 * configures only when this process is not in pid 1's network namespace,
 * so a stray launch on a desktop does not change the host network.
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/inotify.h>

#include "KansoNetServer.h"


static volatile sig_atomic_t sStop = 0;


static void
OnStop(int)
{
	sStop = 1;
}


/* The flag is the only work the handler does. The loop returns and the
   destructor stops wpa_supplicant and dhcp. SIGTERM's default action
   skips that, and the next net_server then starts a second supplicant
   on the same card. SA_RESTART keeps a poll inside FollowSession from
   looking like a failed read. */
static void
WatchStop()
{
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = OnStop;
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART;
	sigaction(SIGTERM, &action, NULL);
	sigaction(SIGINT, &action, NULL);
}


/* active-uid is replaced in place (a temp file, then rename), the same
   way mount_server watches it. The one-time window file lives in that
   directory too. A missing directory is watched for from /run. */
struct SessionWatch {
	int fd;
	int kanso;
	int parent;
};


static bool
OpenSessionWatch(SessionWatch* watch)
{
	watch->fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	watch->kanso = -1;
	watch->parent = -1;
	if (watch->fd < 0)
		return false;
	watch->kanso = inotify_add_watch(watch->fd, "/run/kanso",
		IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_DELETE_SELF);
	if (watch->kanso >= 0)
		return true;
	watch->parent = inotify_add_watch(watch->fd, "/run",
		IN_CREATE | IN_MOVED_TO);
	if (watch->parent >= 0)
		return true;
	close(watch->fd);
	watch->fd = -1;
	return false;
}


static void
DrainSessionWatch(SessionWatch* watch)
{
	alignas(inotify_event) char buf[4096];
	for (;;) {
		ssize_t n = read(watch->fd, buf, sizeof(buf));
		if (n <= 0)
			return;
		for (ssize_t at = 0; at < n;) {
			inotify_event* event =
				reinterpret_cast<inotify_event*>(buf + at);
			at += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
			if ((event->mask & IN_IGNORED) != 0) {
				if (event->wd == watch->kanso)
					watch->kanso = -1;
				if (event->wd == watch->parent)
					watch->parent = -1;
				continue;
			}
			if (watch->kanso >= 0 || event->len == 0)
				continue;
			if (strcmp(event->name, "kanso") != 0)
				continue;
			if ((event->mask & (IN_CREATE | IN_MOVED_TO)) == 0
				|| (event->mask & IN_ISDIR) == 0) {
				continue;
			}
			int wd = inotify_add_watch(watch->fd, "/run/kanso",
				IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE
				| IN_DELETE_SELF);
			if (wd >= 0)
				watch->kanso = wd;
		}
	}
}


int
main(int argc, char** argv)
{
	(void)argc;
	(void)argv;

	NetServer server;
	status_t status = server.Run();
	if (status == B_NOT_ALLOWED) {
		fprintf(stderr, "net_server: not configuring this network namespace\n");
		return 0;
	}
	if (status != B_OK) {
		fprintf(stderr, "net_server: %s\n", strerror(status));
		return 1;
	}

	/* Wake when active-uid or the one-time window changes, and recheck
	   within a second either way. An empty active-uid on a release image
	   takes the links down. */
	WatchStop();
	SessionWatch watch;
	bool watching = OpenSessionWatch(&watch);
	if (!watching) {
		fprintf(stderr, "net_server: not watching /run/kanso: %s\n",
			strerror(errno));
	}
	while (sStop == 0) {
		server.FollowSession();
		if (sStop != 0)
			break;
		if (!watching) {
			sleep(1);
			continue;
		}
		struct pollfd pfd;
		pfd.fd = watch.fd;
		pfd.events = POLLIN;
		int ready = poll(&pfd, 1, 1000);
		if (ready < 0) {
			sleep(1);
			continue;
		}
		if (ready > 0)
			DrainSessionWatch(&watch);
		if (watch.kanso < 0 && watch.parent < 0) {
			watch.parent = inotify_add_watch(watch.fd, "/run",
				IN_CREATE | IN_MOVED_TO);
			if (watch.parent < 0) {
				close(watch.fd);
				watch.fd = -1;
				watching = false;
			}
		}
	}
	if (watching)
		close(watch.fd);
	return 0;
}
