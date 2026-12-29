// The file window for jailed apps.
//
// A panel drawn by the jailed program sees only the jail. This service draws
// it outside, in the session, and hands over copies of what the person
// picked, nothing else. The app learns no folder names and cannot pick.
//
// \0kanso/system/service/file_picker, one request per connection:
//   "OPEN one" or "OPEN many"
//   "OK <n>" then n datagrams "FILE <path in the jail>"
//   "CANCEL"
//   "ERR <reason>"
// Closing the connection closes the window.

#include "JailCopy.h"
#include "ServiceFd.h"

#include <Alert.h>
#include <Application.h>
#include <Entry.h>
#include <FilePanel.h>
#include <FindDirectory.h>
#include <Looper.h>
#include <Message.h>
#include <Messenger.h>
#include <Path.h>
#include <Window.h>

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using kanso::filepicker::Jail;

const size_t kMaxPicks = 500;
const size_t kMaxWindows = 4;

std::mutex gLock;
std::set<std::string> gOpen;  // jails with a request in progress


void
reply(int fd, const std::string& text)
{
	send(fd, text.data(), text.size(), MSG_NOSIGNAL);
}


bool
hung_up(int fd)
{
	pollfd p = {fd, 0, 0};
	return poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR)) != 0;
}


// The peer must be a process kanso-jaild put in a jail of this session. The
// pidfd shows that the pid still named the peer after the cgroup was read.
bool
identify(int fd, Jail* jail)
{
	int pidfd = -1;
	if (kanso::media::service_peer_session(fd, &pidfd) != 0)
		return false;
	struct ucred cred;
	socklen_t size = sizeof(cred);
	bool ok = getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) == 0
		&& cred.uid == geteuid();
	if (ok) {
		std::ifstream file("/proc/" + std::to_string(cred.pid) + "/cgroup");
		std::string text((std::istreambuf_iterator<char>(file)),
			std::istreambuf_iterator<char>());
		pollfd alive = {pidfd, POLLIN, 0};
		ok = kanso::filepicker::parse_jail_cgroup(text, cred.uid, jail)
			&& poll(&alive, 1, 0) == 0;
	}
	close(pidfd);
	return ok;
}


std::string
app_name(const Jail& jail)
{
	std::string name = jail.id;
	name[0] = static_cast<char>(toupper(static_cast<unsigned char>(name[0])));
	return name;
}


// Takes the panel's answer. The panel also sends B_CANCEL when it closes
// after a pick, so the first message decides.
class Answer : public BLooper {
public:
	explicit Answer(int event)
		:
		BLooper("file window answer"),
		fEvent(event)
	{
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what != B_REFS_RECEIVED && message->what != B_CANCEL) {
			BLooper::MessageReceived(message);
			return;
		}
		if (fDone)
			return;
		fDone = true;
		entry_ref ref;
		for (int32 i = 0; message->what == B_REFS_RECEIVED
				&& message->FindRef("refs", i, &ref) == B_OK; i++)
			fRefs.push_back(ref);
		uint64_t one = 1;
		if (write(fEvent, &one, sizeof(one)) < 0)
			fprintf(stderr, "kanso-filepicker: event: %s\n", strerror(errno));
	}

	std::vector<entry_ref> Refs()
	{
		std::vector<entry_ref> refs;
		if (Lock()) {
			refs = fRefs;
			Unlock();
		}
		return refs;
	}

private:
	int fEvent;
	bool fDone = false;
	std::vector<entry_ref> fRefs;
};


// Shows the window until the person answers or the app hangs up. Empty means
// cancelled.
std::vector<entry_ref>
ask(int fd, const Jail& jail, bool many)
{
	std::vector<entry_ref> refs;
	int event = eventfd(0, EFD_CLOEXEC);
	if (event < 0)
		return refs;
	Answer* answer = new Answer(event);
	answer->Run();
	BMessenger target(answer);
	BFilePanel* panel = new BFilePanel(B_OPEN_PANEL, &target, nullptr,
		B_FILE_NODE, many);
	std::string title = app_name(jail)
		+ (many ? ": choose files" : ": choose a file");
	if (panel->Window()->Lock()) {
		panel->Window()->SetTitle(title.c_str());
		// This service has no Deskbar entry. Behind the app's window the
		// panel would be lost, and the app would wait for it.
		panel->Window()->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
		panel->Window()->Unlock();
	}
	panel->Show();

	pollfd wait[2] = {{event, POLLIN, 0}, {fd, 0, 0}};
	while (poll(wait, 2, -1) < 0 && errno == EINTR) {
	}
	if ((wait[0].revents & POLLIN) != 0)
		refs = answer->Refs();
	delete panel;
	if (answer->Lock())
		answer->Quit();
	close(event);
	return refs;
}


void
explain(const Jail& jail, const std::string& name, const std::string& why)
{
	std::string text = app_name(jail) + " did not get \"" + name + "\". ";
	if (why == "space")
		text += "There is not enough free disk space for a copy.";
	else if (why == "link")
		text += "It is a link inside Downloads. Choose the file itself.";
	else if (why == "read")
		text += "The file could not be read.";
	else
		text += "The copy could not be made.";
	BAlert* alert = new BAlert("file window", text.c_str(), "OK", nullptr,
		nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	// A modal alert would block the window of another app's request.
	alert->SetFeel(B_NORMAL_WINDOW_FEEL);
	alert->Go(nullptr);
}


void
hand_over(int fd, const Jail& jail, const std::vector<entry_ref>& refs)
{
	int tmp = kanso::filepicker::open_jail_tmp(jail);
	if (tmp < 0) {
		fprintf(stderr, "kanso-filepicker: %s: no private folder: %s\n",
			jail.id.c_str(), strerror(errno));
		reply(fd, "ERR write");
		return;
	}
	const std::string cgroup = "/sys/fs/cgroup/kanso/session-"
		+ std::to_string(jail.uid) + "/jail-" + jail.id + "-";
	kanso::filepicker::purge_ended_runs(tmp,
		[&cgroup](const std::string& instance) {
			return access((cgroup + instance).c_str(), F_OK) == 0
				|| errno != ENOENT;
		});

	std::string shared;
	BPath home;
	if (find_directory(B_USER_DIRECTORY, &home) == B_OK) {
		char* real = realpath(
			(std::string(home.Path()) + "/Downloads").c_str(), nullptr);
		if (real != nullptr)
			shared = real;
		free(real);
	}

	std::vector<std::string> copies;
	std::string why;
	std::string name;
	for (const entry_ref& ref : refs) {
		BPath path(&ref);
		name = ref.name != nullptr ? ref.name : "";
		std::string source;
		std::string copy;
		why.clear();
		if (path.InitCheck() != B_OK)
			why = "read";
		else if (!kanso::filepicker::resolve_pick(path.Path(), shared, &source))
			why = "link";
		else
			kanso::filepicker::copy_into_jail(tmp, jail, source, name,
				[fd] { return hung_up(fd); }, &copy, &why);
		if (!why.empty())
			break;
		copies.push_back(copy);
	}
	if (why.empty()) {
		reply(fd, "OK " + std::to_string(copies.size()));
		for (const std::string& copy : copies)
			reply(fd, "FILE " + copy);
	} else {
		for (const std::string& copy : copies)
			kanso::filepicker::discard_copy(tmp, copy);
		reply(fd, "ERR " + why);
		if (why != "cancelled")
			explain(jail, name, why);
	}
	close(tmp);
	fprintf(stderr, "kanso-filepicker: %s: %zu of %zu files%s%s\n",
		jail.id.c_str(), why.empty() ? copies.size() : 0, refs.size(),
		why.empty() ? "" : ", ", why.c_str());
}


void
serve(int fd)
{
	timeval limit = {5, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
	// Read first: closing with the request unread would drop the reply.
	char request[32];
	ssize_t size = recv(fd, request, sizeof(request), 0);
	std::string text(request, size > 0 ? static_cast<size_t>(size) : 0);
	Jail jail;
	if (!identify(fd, &jail)) {
		fprintf(stderr, "kanso-filepicker: refused a caller\n");
		reply(fd, "ERR peer");
		close(fd);
		return;
	}
	if (text != "OPEN one" && text != "OPEN many") {
		reply(fd, "ERR request");
		close(fd);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(gLock);
		if (gOpen.size() >= kMaxWindows || !gOpen.insert(jail.id).second) {
			reply(fd, "ERR busy");
			close(fd);
			return;
		}
	}
	std::vector<entry_ref> refs = ask(fd, jail, text == "OPEN many");
	if (refs.empty())
		reply(fd, "CANCEL");
	else if (refs.size() > kMaxPicks)
		reply(fd, "ERR many");
	else
		hand_over(fd, jail, refs);
	{
		std::lock_guard<std::mutex> lock(gLock);
		gOpen.erase(jail.id);
	}
	close(fd);
}


void
accept_loop(int listener)
{
	for (;;) {
		int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
		if (fd < 0) {
			if (errno != EINTR && errno != ECONNABORTED)
				usleep(100000);
			continue;
		}
		std::thread(serve, fd).detach();
	}
}

}  // namespace


int
filepicker_main()
{
	signal(SIGPIPE, SIG_IGN);
	int listener = kanso::media::service_listen_system("file_picker");
	if (listener < 0) {
		fprintf(stderr, "kanso-filepicker: listen: %s\n", strerror(errno));
		return 1;
	}
	BApplication app("application/x-vnd.Kanso-FilePicker");
	if (app.InitCheck() != B_OK) {
		fprintf(stderr, "kanso-filepicker: app: %s\n",
			strerror(app.InitCheck()));
		return 1;
	}
	std::thread(accept_loop, listener).detach();
	app.Run();
	return 0;
}
