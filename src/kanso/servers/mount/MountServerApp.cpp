// Linux mount_server. Tracker already speaks MountServer.h. Volumes that
// are mounted are libkanso's mountinfo list (list_unique_volumes +
// fs_stat_dev). This process does not implement a disk-device kit.
//
// Requests from another uid never arrive: the port transport drops a
// message whose SCM_CREDENTIALS uid is not this process's euid. Init
// runs the server as root, and Tracker runs as root.
#include "mount_util.h"

#include <Alert.h>
#include <FindDirectory.h>
#include <Messenger.h>
#include <Server.h>
#include <StorageDefs.h>
#include <fs_info.h>

#include <MountServer.h>

#include "fs/desktop_volume.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/cdrom.h>
#include <linux/netlink.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <set>
#include <string>
#include <vector>

namespace {

const uint32 kRescan = 'mrsc';
const uint32 kDeviceGone = 'mgon';
const uint32 kShutdown = 'mstp';

int gStopFd = -1;

void
OnSignal(int)
{
	if (gStopFd < 0)
		return;
	uint64_t one = 1;
	ssize_t wrote = write(gStopFd, &one, sizeof(one));
	(void)wrote;
}

std::string
ReadText(const char* path)
{
	FILE* file = fopen(path, "r");
	if (file == nullptr)
		return std::string();
	std::string out;
	char buf[4096];
	size_t n = 0;
	while ((n = fread(buf, 1, sizeof(buf), file)) > 0)
		out.append(buf, n);
	fclose(file);
	return out;
}

std::string
ErrnoText(const char* action, const std::string& what, int err)
{
	return std::string(action) + " " + what + ": " + strerror(err);
}

struct LiveMount {
	std::string devPath;
	std::string point;
	std::string id;
	bool created = false;
	bool optical = false;
};

struct MountedNow {
	dev_t dev = 0;
	std::string point;
	std::string source;
};

// The kernel names the root mount "/dev/root". That node does not exist.
// list_unique_volumes already returned the mount's dev_t, which is the
// block device's rdev. Map it back to the /dev node sysfs uses.
std::string
BlockPathForRdev(dev_t rdev)
{
	if (rdev == 0)
		return std::string();
	for (const std::string& name : ListDir("/sys/class/block")) {
		std::string path = "/dev/" + name;
		struct stat st;
		if (stat(path.c_str(), &st) != 0 || !S_ISBLK(st.st_mode))
			continue;
		if (st.st_rdev == rdev)
			return path;
	}
	return std::string();
}

std::vector<MountedNow>
CurrentMounts()
{
	std::vector<MountedNow> out;
	std::vector<kanso::fs::ListedVolume> rows;
	if (!kanso::fs::list_unique_volumes(&rows))
		return out;
	for (const kanso::fs::ListedVolume& row : rows) {
		fs_info info;
		memset(&info, 0, sizeof(info));
		if (fs_stat_dev(row.dev, &info) != 0)
			continue;
		MountedNow item;
		item.dev = row.dev;
		item.point = row.point;
		item.source = info.device_name;
		if (row.point == "/" || item.source == "/dev/root") {
			std::string block = BlockPathForRdev(row.dev);
			if (!block.empty())
				item.source = block;
		}
		out.push_back(item);
	}
	return out;
}

const MountedNow*
FindSource(const std::vector<MountedNow>& mounts, const std::string& devPath)
{
	for (const MountedNow& mount : mounts) {
		if (mount.source == devPath)
			return &mount;
	}
	return nullptr;
}

std::string
BootSource(const std::vector<MountedNow>& mounts)
{
	for (const MountedNow& mount : mounts) {
		if (mount.point == "/")
			return mount.source;
	}
	return std::string();
}

bool
SameDevice(const std::string& livePath, const std::string& gonePath)
{
	if (livePath == gonePath)
		return true;
	if (livePath.size() <= gonePath.size())
		return false;
	if (livePath.compare(0, gonePath.size(), gonePath) != 0)
		return false;
	char next = livePath[gonePath.size()];
	if (next >= '0' && next <= '9')
		return true;
	return next == 'p' && livePath.size() > gonePath.size() + 1
		&& livePath[gonePath.size() + 1] >= '0'
		&& livePath[gonePath.size() + 1] <= '9';
}

std::vector<std::string>
TakenPoints(const std::vector<MountedNow>& mounts, const std::string& home)
{
	std::vector<std::string> taken;
	for (const MountedNow& mount : mounts)
		taken.push_back(mount.point);
	if (home.empty())
		return taken;
	for (const std::string& name : ListDir(home))
		taken.push_back(home + "/" + name);
	return taken;
}

bool
AccountGid(uid_t uid, gid_t* gid)
{
	char buf[4096];
	struct passwd entry;
	struct passwd* found = nullptr;
	if (getpwuid_r(uid, &entry, buf, sizeof(buf), &found) != 0 || found == nullptr)
		return false;
	*gid = found->pw_gid;
	return true;
}

// The account on the glass. uid 0 is not a signed-in user. When the
// account has no passwd row, the gid is the uid, which is how the
// session directory is owned.
bool
ReadActiveAccount(uid_t* uid, gid_t* gid)
{
	std::string text = ReadText("/run/kanso/active-uid");
	size_t end = text.find_first_of("\r\n");
	if (end != std::string::npos)
		text.resize(end);
	if (text.empty())
		return false;
	for (char c : text) {
		if (c < '0' || c > '9')
			return false;
	}
	char* stop = nullptr;
	unsigned long value = strtoul(text.c_str(), &stop, 10);
	if (stop == nullptr || *stop != '\0' || value == 0)
		return false;
	*uid = static_cast<uid_t>(value);
	if (!AccountGid(*uid, gid))
		*gid = *uid;
	return true;
}

bool
MakeOwnedDir(const std::string& path, mode_t mode, uid_t uid, gid_t gid)
{
	if (mkdir(path.c_str(), mode) != 0 && errno != EEXIST)
		return false;
	struct stat st;
	if (lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
		return false;
	if (chmod(path.c_str(), mode) != 0)
		return false;
	if (chown(path.c_str(), uid, gid) != 0)
		return false;
	return true;
}

// /run/kanso/volumes is root:root 0755. The account directory under it
// is 0700, so another account cannot walk into this user's sticks.
bool
EnsureVolumeHome(uid_t uid, gid_t gid, std::string* home)
{
	if (mkdir("/run/kanso", 0755) != 0 && errno != EEXIST)
		return false;
	if (!MakeOwnedDir("/run/kanso/volumes", 0755, 0, 0))
		return false;
	*home = "/run/kanso/volumes/" + std::to_string(uid);
	return MakeOwnedDir(*home, 0700, uid, gid);
}

}  // namespace

class MountServerApp : public BServer {
public:
	MountServerApp()
		:
		BServer(kMountServerSignature, true, &fStatus),
		fEventFd(-1),
		fThreadStarted(false),
		fStop(false)
	{
	}

	status_t InitStatus() const
	{
		return fStatus;
	}

	void ReadyToRun() override
	{
		const char* safe = getenv("SAFEMODE");
		fSafe = safe != nullptr && strcmp(safe, "yes") == 0;

		char dir[B_PATH_NAME_LENGTH];
		if (find_directory(B_USER_SETTINGS_DIRECTORY, static_cast<dev_t>(-1),
				true, dir, sizeof(dir)) == B_OK) {
			fSettingsPath = std::string(dir) + "/mount_server";
		}
		if (fSettingsPath.empty() || !LoadSettings(fSettingsPath, &fSettings))
			fSettings = DefaultMountSettings();

		fBoot = BootSource(CurrentMounts());
		fBootDisk = BootDisk("/sys/dev/block");
		StartWatcher();
		if (WantInitialAll(fSettings, fSafe))
			MountEligible(false);
		else if (WantInitialRestore(fSettings, fSafe))
			MountEligible(true);
		SaveSettingsFile();
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kGetAutomounterParams:
			{
				BMessage reply;
				WriteSettings(fSettings, &reply);
				message->SendReply(&reply);
				break;
			}
			case kSetAutomounterParams:
			{
				UpdateSettings(&fSettings, *message, false);
				fSettings = EffectiveSettings(fSettings);
				SaveSettingsFile();
				bool rescan = false;
				message->FindBool("rescanNow", &rescan);
				std::string error;
				if (rescan && WantHotplug(fSettings, fSafe))
					error = MountEligible(false);
				Finish(message, error);
				break;
			}
			case kGetMountablePartitions:
			{
				BMessage reply;
				FillPartitions(&reply);
				message->SendReply(&reply);
				break;
			}
			case kMountVolume:
				Finish(message, MountRequested(message));
				break;
			case kMountAllNow:
				Finish(message, MountEligible(false));
				break;
			case kUnmountVolume:
				Finish(message, UnmountRequested(message));
				break;
			case kRescan:
				if (WantHotplug(fSettings, fSafe))
					Finish(message, MountEligible(false));
				break;
			case kDeviceGone:
			{
				const char* name = nullptr;
				if (message->FindString("devname", &name) == B_OK && name != nullptr)
					ForgetDevice(std::string("/dev/") + name);
				break;
			}
			case kShutdown:
				SaveSettingsFile();
				PostMessage(B_QUIT_REQUESTED);
				break;
			default:
				BServer::MessageReceived(message);
				break;
		}
	}

	bool QuitRequested() override
	{
		StopWatcher();
		SaveSettingsFile();
		return true;
	}

	void Watch()
	{
		int uevent = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
			NETLINK_KOBJECT_UEVENT);
		if (uevent >= 0) {
			sockaddr_nl addr;
			memset(&addr, 0, sizeof(addr));
			addr.nl_family = AF_NETLINK;
			addr.nl_groups = 1;
			if (bind(uevent, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
				close(uevent);
				uevent = -1;
			}
		}
		int notify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
		if (notify >= 0 && inotify_add_watch(notify, "/dev", IN_CREATE | IN_MOVED_TO) < 0) {
			close(notify);
			notify = -1;
		}
		int ep = epoll_create1(EPOLL_CLOEXEC);
		if (ep < 0) {
			if (uevent >= 0)
				close(uevent);
			if (notify >= 0)
				close(notify);
			return;
		}
		auto add = [ep](int fd) {
			if (fd < 0)
				return;
			epoll_event ev;
			memset(&ev, 0, sizeof(ev));
			ev.events = EPOLLIN;
			ev.data.fd = fd;
			epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev);
		};
		add(uevent);
		add(notify);
		add(fEventFd);

		std::set<std::string> pending;
		while (!fStop.load()) {
			epoll_event ev;
			memset(&ev, 0, sizeof(ev));
			int n = epoll_wait(ep, &ev, 1, -1);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			if (n == 0)
				continue;
			int fd = ev.data.fd;
			if (fd == fEventFd) {
				uint64_t value = 0;
				ssize_t got = read(fEventFd, &value, sizeof(value));
				(void)got;
				if (!fStop.load())
					PostMessage(kShutdown);
				break;
			}
			if (fd == notify)
				DrainInotify(notify, &pending);
			else if (fd == uevent)
				DrainUevent(uevent, &pending);
		}
		close(ep);
		if (uevent >= 0)
			close(uevent);
		if (notify >= 0)
			close(notify);
	}

private:
	void StartWatcher()
	{
		fEventFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
		gStopFd = fEventFd;
		struct sigaction action;
		memset(&action, 0, sizeof(action));
		action.sa_handler = OnSignal;
		sigaction(SIGTERM, &action, nullptr);
		sigaction(SIGINT, &action, nullptr);
		if (pthread_create(&fThread, nullptr, &WatchMain, this) == 0)
			fThreadStarted = true;
	}

	void StopWatcher()
	{
		fStop.store(true);
		if (fEventFd >= 0) {
			uint64_t one = 1;
			ssize_t wrote = write(fEventFd, &one, sizeof(one));
			(void)wrote;
		}
		if (fThreadStarted) {
			pthread_join(fThread, nullptr);
			fThreadStarted = false;
		}
		if (fEventFd >= 0) {
			close(fEventFd);
			if (gStopFd == fEventFd)
				gStopFd = -1;
			fEventFd = -1;
		}
	}

	static void* WatchMain(void* arg)
	{
		static_cast<MountServerApp*>(arg)->Watch();
		return nullptr;
	}

	void DrainUevent(int fd, std::set<std::string>* pending)
	{
		char buf[16384];
		for (;;) {
			ssize_t n = recv(fd, buf, sizeof(buf), 0);
			if (n < 0)
				return;
			Uevent event;
			if (!ParseUevent(buf, static_cast<size_t>(n), &event))
				continue;
			if (!event.subsystem.empty() && event.subsystem != "block")
				continue;
			if (event.action == "remove") {
				pending->erase(event.devname);
				BMessage gone(kDeviceGone);
				gone.AddString("devname", event.devname.c_str());
				PostMessage(&gone);
				continue;
			}
			if (event.action != "add" && event.action != "change")
				continue;
			struct stat st;
			std::string node = "/dev/" + event.devname;
			if (stat(node.c_str(), &st) == 0)
				PostMessage(kRescan);
			else
				pending->insert(event.devname);
		}
	}

	void DrainInotify(int fd, std::set<std::string>* pending)
	{
		char buf[4096];
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n <= 0)
			return;
		for (ssize_t at = 0; at < n;) {
			auto* event = reinterpret_cast<inotify_event*>(buf + at);
			if (event->len > 0 && pending->erase(event->name) > 0)
				PostMessage(kRescan);
			at += static_cast<ssize_t>(sizeof(inotify_event) + event->len);
		}
	}

	void SaveSettingsFile()
	{
		if (!fSettingsPath.empty())
			SaveSettings(fSettingsPath, fSettings);
	}

	void Finish(BMessage* message, const std::string& error)
	{
		if (message->IsSourceWaiting()) {
			BMessage reply;
			if (error.empty()) {
				reply.AddInt32("status", static_cast<int32>(B_OK));
			} else {
				reply.AddInt32("status", static_cast<int32>(B_ERROR));
				reply.AddString("error", error.c_str());
			}
			message->SendReply(&reply);
			return;
		}
		if (!error.empty())
			Notify(error);
	}

	void Notify(const std::string& text)
	{
		BMessenger tracker("application/x-vnd.Be-TRAK");
		if (tracker.IsValid()) {
			BMessage notice(kMountNotice);
			notice.AddString("text", text.c_str());
			if (tracker.SendMessage(&notice) == B_OK)
				return;
		}
		BAlert* alert = new BAlert("Mount", text.c_str(), "OK", nullptr, nullptr,
			B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go();
	}

	void FillPartitions(BMessage* reply)
	{
		std::string allow = ReadText("/proc/filesystems");
		std::vector<MountedNow> now = CurrentMounts();
		std::vector<BlockPart> parts = ReadBlockSysfs("/sys/class/block");
		for (BlockPart& part : parts) {
			ProbeFilesystem(part.devPath, &part.fsType, &part.label, &part.uuid);
			const MountedNow* mounted = FindSource(now, part.devPath);
			if (mounted == nullptr && !FilesystemAllowed(part.fsType, allow))
				continue;
			BMessage item;
			item.AddString("device", part.devPath.c_str());
			item.AddString("label", part.label.c_str());
			item.AddString("fs_type", part.fsType.c_str());
			item.AddInt64("size", part.sizeBytes);
			item.AddBool("mounted", mounted != nullptr);
			if (mounted != nullptr)
				item.AddInt32("device_id", static_cast<int32>(mounted->dev));
			reply->AddMessage("partition", &item);
		}
	}

	std::string MountEligible(bool restoreOnly)
	{
		std::string allow = ReadText("/proc/filesystems");
		std::string swaps = ReadText("/proc/swaps");
		std::vector<BlockPart> parts = ReadBlockSysfs("/sys/class/block");
		std::string errors;
		for (BlockPart& part : parts) {
			ProbeFilesystem(part.devPath, &part.fsType, &part.label, &part.uuid);
			std::vector<MountedNow> now = CurrentMounts();
			bool mounted = FindSource(now, part.devPath) != nullptr;
			bool wanted = false;
			if (restoreOnly) {
				const std::string& id = part.uuid.empty() ? part.devPath : part.uuid;
				wanted = !mounted && (std::find(fSettings.mounted.begin(),
					fSettings.mounted.end(), id) != fSettings.mounted.end()
					|| std::find(fSettings.mounted.begin(), fSettings.mounted.end(),
						part.devPath) != fSettings.mounted.end());
			} else {
				wanted = ShouldMount(part, allow, swaps, fBoot, mounted, fBootDisk);
			}
			if (!wanted)
				continue;
			if (restoreOnly && !ShouldMount(part, allow, swaps, fBoot, mounted, fBootDisk))
				continue;
			std::string error = MountOne(part);
			if (!error.empty()) {
				if (!errors.empty())
					errors.push_back('\n');
				errors += error;
			}
		}
		SaveSettingsFile();
		return errors;
	}

	std::string MountRequested(BMessage* message)
	{
		const char* device = nullptr;
		if (message->FindString("device", &device) != B_OK || device == nullptr)
			return "The mount request did not name a device.";
		std::vector<BlockPart> parts = ReadBlockSysfs("/sys/class/block");
		for (BlockPart& part : parts) {
			if (part.devPath != device)
				continue;
			ProbeFilesystem(part.devPath, &part.fsType, &part.label, &part.uuid);
			std::vector<MountedNow> now = CurrentMounts();
			if (FindSource(now, part.devPath) != nullptr)
				return std::string();
			std::string allow = ReadText("/proc/filesystems");
			std::string swaps = ReadText("/proc/swaps");
			if (!ShouldMount(part, allow, swaps, fBoot, false, fBootDisk))
				return "Cannot mount " + part.devPath + ".";
			std::string error = MountOne(part);
			SaveSettingsFile();
			return error;
		}
		return std::string("No such partition: ") + device;
	}

	std::string MountOne(const BlockPart& part)
	{
		uid_t uid = 0;
		gid_t gid = 0;
		if (!ReadActiveAccount(&uid, &gid))
			return "No signed-in user; " + part.devPath + " was not mounted.";
		std::string home;
		if (!EnsureVolumeHome(uid, gid, &home))
			return ErrnoText("Could not mount", part.devPath, errno);
		std::vector<std::string> taken = TakenPoints(CurrentMounts(), home);
		std::string point = MountPointFor(home, part.label, part.name, taken);
		bool created = mkdir(point.c_str(), 0755) == 0;
		if (!created && errno != EEXIST)
			return ErrnoText("Could not mount", part.devPath, errno);

		// The stick is untrusted. Programs come from the depot, so the
		// mount is noexec. A device the kernel reports read-only, and
		// optical filesystems, are mounted ro. An unclean filesystem
		// fails here. Nothing runs fsck.
		unsigned long flags = MountFlagsFor(part.readOnly, part.fsType);
		std::string data = MountDataFor(part.fsType, uid, gid);
		const char* options = data.empty() ? nullptr : data.c_str();
		if (mount(part.devPath.c_str(), point.c_str(), part.fsType.c_str(), flags,
				options) != 0) {
			int err = errno;
			if (created)
				rmdir(point.c_str());
			return ErrnoText("Could not mount", part.devPath, err);
		}
		fprintf(stderr, "mount_server: mounted %s at %s (%s)\n",
			part.devPath.c_str(), point.c_str(), part.fsType.c_str());
		LiveMount live;
		live.devPath = part.devPath;
		live.point = point;
		live.id = part.uuid.empty() ? part.devPath : part.uuid;
		live.created = created;
		live.optical = part.optical;
		fLive.push_back(live);
		if (std::find(fSettings.mounted.begin(), fSettings.mounted.end(), live.id)
				== fSettings.mounted.end()) {
			fSettings.mounted.push_back(live.id);
		}
		return std::string();
	}

	std::string UnmountRequested(BMessage* message)
	{
		const char* device = nullptr;
		std::string devPath;
		std::string point;
		bool optical = false;
		if (message->FindString("device", &device) == B_OK && device != nullptr)
			devPath = device;

		std::vector<MountedNow> now = CurrentMounts();
		if (!devPath.empty()) {
			const MountedNow* found = FindSource(now, devPath);
			if (found == nullptr)
				return "Could not unmount " + devPath + ".";
			point = found->point;
		} else {
			int32 wire = 0;
			if (message->FindInt32("device_id", &wire) != B_OK)
				return "Could not unmount the volume.";
			dev_t dev = static_cast<dev_t>(static_cast<uint32>(wire));
			for (const MountedNow& mount : now) {
				if (mount.dev == dev) {
					point = mount.point;
					devPath = mount.source;
					break;
				}
			}
			if (point.empty())
				return "Could not unmount the volume.";
		}
		if (point == "/" || (!fBoot.empty() && devPath == fBoot))
			return "The boot volume cannot be unmounted.";
		for (const LiveMount& live : fLive) {
			if (live.devPath == devPath)
				optical = live.optical;
		}
		// compare() takes a count. "/dev/sr" is 7 characters; 6 never matches.
		if (!optical && devPath.compare(0, 7, "/dev/sr") == 0)
			optical = true;
		return UnmountPath(devPath, point, optical, true);
	}

	std::string UnmountPath(const std::string& devPath, const std::string& point,
		bool optical, bool eject)
	{
		// The Tracker's menu may still be releasing the volume directory
		// when this request arrives. Retry a busy mount briefly.
		int err = 0;
		bool unmounted = false;
		for (int attempt = 0; attempt < 8; attempt++) {
			if (umount2(point.c_str(), 0) == 0) {
				unmounted = true;
				break;
			}
			err = errno;
			if (err != EBUSY)
				break;
			usleep(25000);
		}
		if (!unmounted)
			return ErrnoText("Could not unmount", point, err);
		fprintf(stderr, "mount_server: unmounted %s\n", point.c_str());
		bool created = false;
		std::string id;
		for (size_t i = 0; i < fLive.size();) {
			if (fLive[i].devPath != devPath && fLive[i].point != point) {
				i++;
				continue;
			}
			created = fLive[i].created;
			id = fLive[i].id;
			optical = optical || fLive[i].optical;
			fLive.erase(fLive.begin() + static_cast<std::ptrdiff_t>(i));
		}
		if (!id.empty()) {
			fSettings.mounted.erase(std::remove(fSettings.mounted.begin(),
				fSettings.mounted.end(), id), fSettings.mounted.end());
		}
		fSettings.mounted.erase(std::remove(fSettings.mounted.begin(),
			fSettings.mounted.end(), devPath), fSettings.mounted.end());
		if (created)
			rmdir(point.c_str());
		SaveSettingsFile();
		if (eject && optical && fSettings.ejectWhenUnmounting)
			return Eject(devPath);
		return std::string();
	}

	void ForgetDevice(const std::string& gonePath)
	{
		std::vector<LiveMount> copy = fLive;
		for (const LiveMount& live : copy) {
			if (!SameDevice(live.devPath, gonePath))
				continue;
			std::string error = UnmountPath(live.devPath, live.point, live.optical, false);
			if (!error.empty())
				Notify(error);
		}
	}

	std::string Eject(const std::string& devPath)
	{
		int fd = open(devPath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			return ErrnoText("Could not eject", devPath, errno);
		int rc = ioctl(fd, CDROMEJECT, 0);
		int err = errno;
		close(fd);
		if (rc != 0)
			return ErrnoText("Could not eject", devPath, err);
		fprintf(stderr, "mount_server: ejected %s\n", devPath.c_str());
		return std::string();
	}

	status_t fStatus;
	std::atomic<bool> fStop;
	bool fSafe = false;
	bool fThreadStarted;
	pthread_t fThread;
	int fEventFd;
	std::string fSettingsPath;
	std::string fBoot;
	std::string fBootDisk;
	MountSettings fSettings;
	// Mounts this process created. A hotplug remove unmounts only these.
	// A volume that was already mounted is left alone unless the user
	// asks to unmount it. The boot device is never mounted or unmounted.
	std::vector<LiveMount> fLive;
};

int
mount_server_main()
{
	MountServerApp app;
	if (app.InitStatus() != B_OK) {
		fprintf(stderr, "mount_server: failed to start (%d)\n",
			static_cast<int>(app.InitStatus()));
		return 1;
	}
	app.Run();
	return 0;
}
