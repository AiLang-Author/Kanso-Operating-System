/*
 * OS Installer. The window lists whole disks other than the boot disk
 * and asks for confirmation. A desktop click is the signed-in account,
 * so the write goes through the root helper (Installer --helper), which
 * runs kanso-install. Boot starts that helper.
 *
 * kanso-growroot is this binary under another name. It asks the same
 * helper to run kanso-growroot.sh --again, which grows the root partition
 * and its filesystem into the free space after it. Nothing is removed.
 */

#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <Messenger.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextView.h>
#include <Window.h>

#include <cstddef>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <vector>


static const char* kSignature = "application/x-vnd.Kanso-Installer";
static const char kSockName[] = "kanso/install";
static const uint32 kMsgScan = 'scan';
static const uint32 kMsgSelect = 'selc';
static const uint32 kMsgInstall = 'inst';
static const uint32 kMsgSetup = 'setp';
static const uint32 kMsgLine = 'line';
static const uint32 kMsgDone = 'done';
static const char kDriveSetup[] = "/usr/bin/DriveSetup";


static const char kGrowBin[] = "/usr/lib/kanso/kanso-growroot.sh";


static const char*
InstallBin()
{
	const char* env = getenv("KANSO_INSTALL");
	if (env != nullptr && env[0] != '\0')
		return env;
	return "/usr/sbin/kanso-install";
}


static bool
DeviceNameOk(const char* device)
{
	if (device == nullptr || std::strncmp(device, "/dev/", 5) != 0)
		return false;
	const char* name = device + 5;
	if (name[0] == '\0')
		return false;
	for (const char* p = name; *p != '\0'; p++) {
		char c = *p;
		bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '_' || c == '-';
		if (!ok)
			return false;
	}
	return true;
}


static bool
WriteAll(int fd, const char* data, size_t size)
{
	while (size > 0) {
		ssize_t wrote = send(fd, data, size, MSG_NOSIGNAL);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		data += wrote;
		size -= static_cast<size_t>(wrote);
	}
	return true;
}


static void
PostLine(const BMessenger& messenger, const std::string& text)
{
	BMessage message(kMsgLine);
	message.AddString("text", text.c_str());
	messenger.SendMessage(&message);
}


static void
PostDone(const BMessenger& messenger, int status)
{
	BMessage message(kMsgDone);
	message.AddInt32("status", status);
	messenger.SendMessage(&message);
}


// Runs kanso-install --apply. Each output line is posted to the window.
static int
ApplyDirect(const BMessenger& messenger, const std::string& device)
{
	int fds[2];
	if (pipe(fds) != 0) {
		PostLine(messenger, "kanso-install: could not start");
		return 1;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		PostLine(messenger, "kanso-install: could not start");
		return 1;
	}
	if (pid == 0) {
		dup2(fds[1], 1);
		dup2(fds[1], 2);
		close(fds[0]);
		close(fds[1]);
		setenv("KANSO_INSTALL_CONFIRM", device.c_str(), 1);
		execl(InstallBin(), "kanso-install", "--apply", device.c_str(),
			static_cast<char*>(nullptr));
		_exit(127);
	}
	close(fds[1]);
	std::string pending;
	char buf[512];
	for (;;) {
		ssize_t got = read(fds[0], buf, sizeof(buf));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (got == 0)
			break;
		pending.append(buf, static_cast<size_t>(got));
		for (;;) {
			size_t nl = pending.find('\n');
			if (nl == std::string::npos)
				break;
			PostLine(messenger, pending.substr(0, nl));
			pending.erase(0, nl + 1);
		}
	}
	if (!pending.empty())
		PostLine(messenger, pending);
	close(fds[0]);
	int status = 1;
	int rc = 0;
	if (waitpid(pid, &rc, 0) == pid && WIFEXITED(rc))
		status = WEXITSTATUS(rc);
	return status;
}


class DiskItem : public BStringItem {
public:
								DiskItem(const char* label, const char* device,
									int parts, long long bytes);
			const char*			Device() const;
			int					Parts() const;
			long long			Bytes() const;

private:
			BString				fDevice;
			int					fParts;
			long long			fBytes;
};


DiskItem::DiskItem(const char* label, const char* device, int parts,
	long long bytes)
	:
	BStringItem(label),
	fDevice(device),
	fParts(parts),
	fBytes(bytes)
{
}


const char*
DiskItem::Device() const
{
	return fDevice.String();
}


int
DiskItem::Parts() const
{
	return fParts;
}


long long
DiskItem::Bytes() const
{
	return fBytes;
}


// DriveSetup is a separate program. A double fork leaves no zombie
// and does not disturb waitpid of the install helper.
static void
OpenDriveSetup()
{
	if (access(kDriveSetup, X_OK) != 0)
		return;
	pid_t pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		if (fork() > 0)
			_exit(0);
		setsid();
		int fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
			if (fd > 2)
				close(fd);
		}
		execl(kDriveSetup, "DriveSetup", static_cast<char*>(nullptr));
		_exit(127);
	}
	waitpid(pid, nullptr, 0);
}


class InstallerWindow : public BWindow {
public:
								InstallerWindow();
	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

private:
			void				Scan();
			void				Confirm();
			void				Append(const char* text);
			void				Finish(int status);
			void				SetBusy(bool busy);
			bool				SelectionFits() const;

			BListView*			fList;
			BTextView*			fLog;
			BButton*			fInstall;
			BButton*			fScan;
			BButton*			fSetup;
			BString				fKind;
			long long			fNeed;
			bool				fBusy;
			pthread_t			fThread;
};


struct ApplyJob {
	BMessenger					messenger;
	std::string					device;
};


static void*
ApplyThread(void* argument)
{
	ApplyJob* job = static_cast<ApplyJob*>(argument);
	int status = 1;
	if (geteuid() == 0) {
		status = ApplyDirect(job->messenger, job->device);
	} else {
		int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		sockaddr_un address;
		std::memset(&address, 0, sizeof(address));
		address.sun_family = AF_UNIX;
		std::memcpy(address.sun_path + 1, kSockName, sizeof(kSockName) - 1);
		socklen_t length = static_cast<socklen_t>(
			offsetof(sockaddr_un, sun_path) + sizeof(kSockName));
		if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&address),
				length) != 0) {
			if (fd >= 0)
				close(fd);
			PostLine(job->messenger,
				"The install service is not running.");
			PostDone(job->messenger, 1);
			delete job;
			return nullptr;
		}
		std::string request = "APPLY " + job->device + "\n";
		if (!WriteAll(fd, request.data(), request.size())) {
			close(fd);
			PostLine(job->messenger, "The install service did not answer.");
			PostDone(job->messenger, 1);
			delete job;
			return nullptr;
		}
		shutdown(fd, SHUT_WR);
		std::string pending;
		char buf[512];
		for (;;) {
			ssize_t got = recv(fd, buf, sizeof(buf), 0);
			if (got < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			if (got == 0)
				break;
			pending.append(buf, static_cast<size_t>(got));
			for (;;) {
				size_t nl = pending.find('\n');
				if (nl == std::string::npos)
					break;
				std::string line = pending.substr(0, nl);
				pending.erase(0, nl + 1);
				if (line.compare(0, 8, "\x1eSTATUS ") == 0) {
					status = std::atoi(line.c_str() + 8);
					continue;
				}
				PostLine(job->messenger, line);
			}
		}
		close(fd);
	}
	PostDone(job->messenger, status);
	delete job;
	return nullptr;
}


InstallerWindow::InstallerWindow()
	:
	BWindow(BRect(80, 60, 640, 520), "OS Installer", B_TITLED_WINDOW,
		B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
	fList(new BListView("disks")),
	fLog(new BTextView("log")),
	fInstall(new BButton("install", "Install", new BMessage(kMsgInstall))),
	fScan(new BButton("scan", "Rescan", new BMessage(kMsgScan))),
	fSetup(new BButton("setup", "Drive setup", new BMessage(kMsgSetup))),
	fNeed(0),
	fBusy(false),
	fThread(0)
{
	FILE* kind = std::fopen("/etc/kanso/image-kind", "r");
	if (kind != nullptr) {
		char buf[64];
		if (std::fgets(buf, sizeof(buf), kind) != nullptr)
			fKind = buf;
		std::fclose(kind);
		fKind.RemoveAll("\n");
	}

	fList->SetExplicitMinSize(BSize(460, 140));
	fLog->MakeEditable(false);
	fLog->MakeSelectable(true);
	fLog->SetExplicitMinSize(BSize(460, 160));
	BScrollView* disks = new BScrollView("disks-scroll", fList, 0, false, true);
	BScrollView* log = new BScrollView("log-scroll", fLog, 0, false, true);

	const char* lead = "Copy this live system onto another disk. "
		"The chosen disk is erased. Accounts are copied as they are now.";
	if (fKind == "installed") {
		lead = "This computer is already installed. "
			"You can copy it onto another disk. That disk is erased.";
	} else if (fKind != "usb" && fKind != "live") {
		lead = "OS Installer runs from a Kanso USB stick "
			"or from an installed Kanso system.";
	}

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(new BStringView("lead", lead))
		.Add(disks)
		.AddGroup(B_HORIZONTAL)
			.Add(fScan)
			.Add(fSetup)
			.AddGlue()
			.Add(fInstall)
		.End()
		.Add(log);

	fList->SetSelectionMessage(new BMessage(kMsgSelect));
	fList->SetTarget(this);
	fInstall->SetEnabled(false);
	if (fKind != "usb" && fKind != "live" && fKind != "installed") {
		fScan->SetEnabled(false);
		fSetup->SetEnabled(false);
		return;
	}
	Scan();
}


bool
InstallerWindow::QuitRequested()
{
	if (fBusy)
		return false;
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}


bool
InstallerWindow::SelectionFits() const
{
	DiskItem* item = dynamic_cast<DiskItem*>(
		fList->ItemAt(fList->CurrentSelection()));
	if (item == nullptr || !DeviceNameOk(item->Device()))
		return false;
	if (fNeed > 0 && item->Bytes() > 0 && item->Bytes() < fNeed)
		return false;
	return true;
}


void
InstallerWindow::SetBusy(bool busy)
{
	fBusy = busy;
	fScan->SetEnabled(!busy);
	fSetup->SetEnabled(!busy);
	fInstall->SetEnabled(!busy && SelectionFits());
}


void
InstallerWindow::Append(const char* text)
{
	if (text == nullptr)
		return;
	fLog->Select(fLog->TextLength(), fLog->TextLength());
	fLog->Insert(text);
	fLog->Insert("\n");
	fLog->ScrollToOffset(fLog->TextLength());
}


void
InstallerWindow::Scan()
{
	if (fBusy)
		return;
	while (fList->CountItems() > 0)
		delete fList->RemoveItem(int32(0));
	fLog->SetText("");
	fInstall->SetEnabled(false);

	int fds[2];
	if (pipe(fds) != 0) {
		Append("Could not list disks.");
		return;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		Append("Could not list disks.");
		return;
	}
	if (pid == 0) {
		dup2(fds[1], 1);
		dup2(fds[1], 2);
		close(fds[0]);
		close(fds[1]);
		execl(InstallBin(), "kanso-install", "--list",
			static_cast<char*>(nullptr));
		_exit(127);
	}
	close(fds[1]);
	std::string text;
	char buf[512];
	for (;;) {
		ssize_t got = read(fds[0], buf, sizeof(buf));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (got == 0)
			break;
		text.append(buf, static_cast<size_t>(got));
	}
	close(fds[0]);
	int rc = 0;
	waitpid(pid, &rc, 0);

	fNeed = 0;
	bool blank = false;
	size_t at = 0;
	while (at < text.size()) {
		size_t nl = text.find('\n', at);
		std::string line = text.substr(at,
			nl == std::string::npos ? std::string::npos : nl - at);
		at = nl == std::string::npos ? text.size() : nl + 1;
		std::vector<std::string> field;
		size_t pos = 0;
		while (pos <= line.size()) {
			size_t tab = line.find('\t', pos);
			if (tab == std::string::npos) {
				field.push_back(line.substr(pos));
				break;
			}
			field.push_back(line.substr(pos, tab - pos));
			pos = tab + 1;
		}
		if (field.size() >= 3 && field[0] == "#" && field[1] == "need") {
			fNeed = std::atoll(field[2].c_str());
			continue;
		}
		if (field.size() < 3)
			continue;
		std::string device = field[0];
		std::string model = field[1];
		std::string size = field[2];
		int parts = field.size() >= 4 ? std::atoi(field[3].c_str()) : -1;
		long long bytes = field.size() >= 5 ? std::atoll(field[4].c_str()) : 0;
		if (!DeviceNameOk(device.c_str()))
			continue;
		if (parts == 0)
			blank = true;
		BString label(model.c_str());
		label << "  " << size.c_str() << "  " << device.c_str();
		if (fNeed > 0 && bytes > 0 && bytes < fNeed)
			label << "  too small";
		fList->AddItem(new DiskItem(label.String(), device.c_str(),
			parts, bytes));
		if (parts > 0) {
			BString found("Found ");
			found << size.c_str() << " on " << device.c_str();
			found << ". Choose Install. Everything on that disk is erased.";
			Append(found.String());
		}
	}
	if (fList->CountItems() == 0) {
		Append("No other disk was found.");
	} else if (blank) {
		Append("No partition was found. Opening Drive setup.");
		OpenDriveSetup();
	} else if (fList->CountItems() > 0) {
		fList->Select(0);
		fInstall->SetEnabled(SelectionFits());
	}
}


void
InstallerWindow::Confirm()
{
	if (fBusy)
		return;
	int32 index = fList->CurrentSelection();
	DiskItem* item = dynamic_cast<DiskItem*>(fList->ItemAt(index));
	if (item == nullptr || !DeviceNameOk(item->Device()))
		return;

	BString text("Install Kanso onto ");
	text << item->Device();
	text << "?\n\nEverything on that disk is erased.";
	BAlert* alert = new BAlert("confirm", text.String(), "Cancel", "Install",
		nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	if (alert->Go() != 1)
		return;

	ApplyJob* job = new ApplyJob;
	job->messenger = BMessenger(this);
	job->device = item->Device();
	SetBusy(true);
	Append(std::string("Installing onto ").append(item->Device()).c_str());
	if (pthread_create(&fThread, nullptr, ApplyThread, job) != 0) {
		delete job;
		SetBusy(false);
		Append("Could not start the install.");
	} else {
		pthread_detach(fThread);
	}
}


void
InstallerWindow::Finish(int status)
{
	SetBusy(false);
	if (status == 0) {
		Append("Finished. Restart, remove the USB stick, and boot the disk "
			"you installed onto.");
	} else {
		Append("The install did not finish.");
	}
}


void
InstallerWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgScan:
			Scan();
			break;
		case kMsgSelect:
			if (!fBusy) {
				bool fits = SelectionFits();
				fInstall->SetEnabled(fits);
				if (!fits && fList->CurrentSelection() >= 0) {
					Append("This disk is too small for Kanso. "
						"Nothing was written.");
				}
			}
			break;
		case kMsgSetup:
			OpenDriveSetup();
			break;
		case kMsgInstall:
			Confirm();
			break;
		case kMsgLine:
		{
			const char* text = nullptr;
			if (message->FindString("text", &text) == B_OK)
				Append(text);
			break;
		}
		case kMsgDone:
		{
			int32 status = 1;
			message->FindInt32("status", &status);
			Finish(status);
			break;
		}
		default:
			BWindow::MessageReceived(message);
			break;
	}
}


class InstallerApp : public BApplication {
public:
								InstallerApp();
	virtual	void				ReadyToRun();
};


InstallerApp::InstallerApp()
	:
	BApplication(kSignature)
{
}


void
InstallerApp::ReadyToRun()
{
	InstallerWindow* window = new InstallerWindow();
	window->Show();
}


static bool
ReadLine(int fd, std::string* line)
{
	line->clear();
	char byte;
	for (;;) {
		ssize_t got = recv(fd, &byte, 1, 0);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return false;
		}
		if (got == 0)
			return !line->empty();
		if (byte == '\n')
			return true;
		if (line->size() < 200)
			line->push_back(byte);
	}
}


// Runs PATH ARG [DEVICE] with its output sent to CONN, then the status
// line. A DEVICE is also the kanso-install confirmation.
static int
StreamChild(int conn, const char* path, const char* arg, const char* device)
{
	int fds[2];
	if (pipe(fds) != 0)
		return 1;
	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return 1;
	}
	if (pid == 0) {
		dup2(fds[1], 1);
		dup2(fds[1], 2);
		close(fds[0]);
		close(fds[1]);
		if (device != nullptr) {
			setenv("KANSO_INSTALL_CONFIRM", device, 1);
			execl(path, path, arg, device, static_cast<char*>(nullptr));
		} else {
			execl(path, path, arg, static_cast<char*>(nullptr));
		}
		_exit(127);
	}
	close(fds[1]);
	char buf[512];
	for (;;) {
		ssize_t got = read(fds[0], buf, sizeof(buf));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (got == 0)
			break;
		WriteAll(conn, buf, static_cast<size_t>(got));
	}
	close(fds[0]);
	int status = 1;
	int rc = 0;
	if (waitpid(pid, &rc, 0) == pid && WIFEXITED(rc))
		status = WEXITSTATUS(rc);
	char tail[64];
	std::snprintf(tail, sizeof(tail), "\n\x1eSTATUS %d\n", status);
	WriteAll(conn, tail, std::strlen(tail));
	return status;
}


static int
Refuse(int conn, const char* note, int status)
{
	WriteAll(conn, note, std::strlen(note));
	return status;
}


// APPLY /dev/NAME installs to that disk. GROWROOT grows the root
// partition into the free space after it.
static int
Serve(int conn)
{
	struct ucred cred;
	socklen_t credLen = sizeof(cred);
	if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cred, &credLen) != 0
		|| (cred.uid != 0 && cred.uid < 1000))
		return Refuse(conn, "kanso-install: refused\n\x1eSTATUS 1\n", 1);
	std::string request;
	if (!ReadLine(conn, &request))
		return Refuse(conn, "kanso-install: bad request\n\x1eSTATUS 7\n", 7);
	if (request == "GROWROOT")
		return StreamChild(conn, kGrowBin, "--again", nullptr);
	if (request.compare(0, 6, "APPLY ") != 0)
		return Refuse(conn, "kanso-install: bad request\n\x1eSTATUS 7\n", 7);
	std::string device = request.substr(6);
	if (!DeviceNameOk(device.c_str()))
		return Refuse(conn, "kanso-install: bad device\n\x1eSTATUS 4\n", 4);
	return StreamChild(conn, InstallBin(), "--apply", device.c_str());
}


// kanso-growroot: root runs the script itself; an account asks the helper.
// The helper's output goes to stdout. Returns the script's status.
static int
GrowRootMain()
{
	if (geteuid() == 0) {
		execl(kGrowBin, kGrowBin, "--again", static_cast<char*>(nullptr));
		std::perror(kGrowBin);
		return 127;
	}
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	sockaddr_un address;
	std::memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	std::memcpy(address.sun_path + 1, kSockName, sizeof(kSockName) - 1);
	socklen_t length = static_cast<socklen_t>(
		offsetof(sockaddr_un, sun_path) + sizeof(kSockName));
	if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&address),
			length) != 0) {
		std::fprintf(stderr, "kanso-growroot: the install service is not "
			"running (it runs on USB and installed systems)\n");
		return 1;
	}
	const char request[] = "GROWROOT\n";
	if (!WriteAll(fd, request, sizeof(request) - 1)) {
		std::fprintf(stderr, "kanso-growroot: the install service did not "
			"answer\n");
		close(fd);
		return 1;
	}
	shutdown(fd, SHUT_WR);
	int status = 1;
	std::string pending;
	char buf[512];
	for (;;) {
		ssize_t got = recv(fd, buf, sizeof(buf), 0);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		pending.append(buf, static_cast<size_t>(got));
		size_t nl;
		while ((nl = pending.find('\n')) != std::string::npos) {
			std::string line = pending.substr(0, nl);
			pending.erase(0, nl + 1);
			if (line.compare(0, 8, "\x1eSTATUS ") == 0)
				status = std::atoi(line.c_str() + 8);
			else if (!line.empty())
				std::printf("%s\n", line.c_str());
		}
	}
	close(fd);
	return status;
}


static int
HelperMain()
{
	if (geteuid() != 0) {
		std::fprintf(stderr, "Installer: the helper has to run as root\n");
		return 1;
	}
	pid_t pid = fork();
	if (pid < 0)
		return 1;
	if (pid > 0)
		_exit(0);
	if (setsid() < 0)
		_exit(1);
	int nullFd = open("/dev/null", O_RDWR);
	if (nullFd >= 0) {
		dup2(nullFd, 0);
		dup2(nullFd, 1);
		dup2(nullFd, 2);
		if (nullFd > 2)
			close(nullFd);
	}
	signal(SIGPIPE, SIG_IGN);

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		_exit(1);
	sockaddr_un address;
	std::memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	std::memcpy(address.sun_path + 1, kSockName, sizeof(kSockName) - 1);
	socklen_t length = static_cast<socklen_t>(
		offsetof(sockaddr_un, sun_path) + sizeof(kSockName));
	if (bind(fd, reinterpret_cast<sockaddr*>(&address), length) != 0) {
		// Already running.
		_exit(errno == EADDRINUSE ? 0 : 1);
	}
	if (listen(fd, 1) != 0)
		_exit(1);
	for (;;) {
		int conn = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
		if (conn < 0) {
			if (errno == EINTR)
				continue;
			_exit(1);
		}
		Serve(conn);
		close(conn);
	}
}


int
main(int argc, char** argv)
{
	if (argc > 1 && std::strcmp(argv[1], "--helper") == 0)
		return HelperMain();
	const char* base = std::strrchr(argv[0], '/');
	base = base != nullptr ? base + 1 : argv[0];
	if (std::strcmp(base, "kanso-growroot") == 0
		|| (argc > 1 && std::strcmp(argv[1], "--grow-root") == 0))
		return GrowRootMain();
	InstallerApp app;
	app.Run();
	return 0;
}
