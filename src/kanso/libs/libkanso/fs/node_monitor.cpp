// Node monitoring over inotify plus a /proc/self/mountinfo poll. Pair
// IN_MOVED_FROM/TO by cookie inside one read and across a single pending
// batch. Unpaired FROM becomes B_ENTRY_REMOVED, unpaired TO becomes
// B_ENTRY_CREATED.
//
// Mounts: the mountinfo fd is polled for POLLPRI (the kernel also sets
// POLLERR). The baseline is taken before the thread polls, so the first
// spurious POLLPRI diffs empty. Added and removed dev_t values are
// delivered to every B_WATCH_MOUNT listener.
//
// Each event is sent to the listener port as a B_NODE_MONITOR KMessage
// and then passed to the sink. Do not construct a BMessenger or a
// BMessage here. A dev_t that does not survive the int32
// wire is reported and not delivered as a different volume.
//
// Document folders (/users, /shared, /sandboxes) are not inotify watches.
// Kanso apps change them through FileTree's socket, and inotify on the
// kernel view never sees those changes. The watcher thread reads
// FileTree's change counter every kDocPollMs instead. When it moved, each
// watched document folder is listed again (the server checks the listing
// like any other) and the difference becomes created, removed and moved
// events, moves paired by node across the watched folders. A watched
// document node gets a size check. Kernel-view changes move the same
// counter, so this one path covers both.
//
// Limits: inotify is not recursive, IN_Q_OVERFLOW is dropped, IN_ATTRIB
// cannot name the attribute (the "attr" field is omitted so Tracker still
// takes the stat path), and a move's node id is 0 when the source name is
// already gone. An attribute this process writes through the FileTree
// socket is delivered as B_ATTR_CHANGED with the name in "attr"
// (note_local_attr). The file's own B_WATCH_ATTR listeners get it, and so
// does a parent folder watched with B_WATCH_CHILDREN | B_WATCH_ATTR.
// Tracker watches the folder, not each file. Writes by other processes
// are not.
#include "fs/desktop_volume.h"
#include "fs/node_monitor.h"
#include "fs/path_cache.h"
#include "fs/posix_status.h"
#include "fs/vfs_session.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <unistd.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <AppDefs.h>
#include <NodeMonitor.h>
#include <TypeConstants.h>
#include <kernel/util/KMessage.h>
#include <syscalls.h>

namespace kanso {
namespace fs {

constexpr uint32 kNameFlags = B_WATCH_NAME | B_WATCH_DIRECTORY | B_WATCH_CHILDREN;
constexpr uint32 kStatFlags = B_WATCH_STAT | B_WATCH_INTERIM_STAT;

struct Listener {
	dev_t device = 0;
	ino_t node = 0;
	uint32 flags = 0;
	port_id port = -1;
	uint32 token = 0;
};

struct Watch {
	int wd = -1;
	std::string path;
	dev_t dev = 0;
	ino_t ino = 0;
	bool document = false;
};

// What a document watch last saw. listed: entries hold a listing. sized:
// size holds a STAT.
struct DocState {
	bool listed = false;
	bool sized = false;
	std::map<std::string, VfsEntry> entries;
	off_t size = 0;
};

constexpr int kDocPollMs = 2000;

struct HeldMove {
	int wd = -1;
	uint32 cookie = 0;
	std::string name;
};

class NoopSink : public NodeMonitorSink {
public:
	void OnNodeEvent(const NodeMonitorEvent&) override {}
};

std::mutex gLock;
std::mutex gSinkLock;
NoopSink gNoop;
NodeMonitorSink* gSink = &gNoop;

int gInotify = -1;
int gEventFd = -1;
int gMountInfoFd = -1;
bool gMountOpenFailed = false;
pthread_t gThread;
bool gThreadLive = false;
bool gReady = false;
std::atomic<bool> gStop{false};

struct MountSnap {
	dev_t dev = 0;
	std::string point;
};

std::vector<MountSnap> gMountBaseline;
bool gMountBaselineReady = false;
bool gMountOverride = false;

std::vector<Listener> gListeners;
std::map<int, Watch> gWatches;
// Document watches have negative keys, so no inotify descriptor clashes.
std::map<int, DocState> gDocState;
int gNextDocWd = -2;
std::atomic<bool> gHaveDocs{false};
// Watcher thread only.
uint64_t gDocCount = 0;
bool gDocCountReady = false;
// Watcher thread only. Cookie → IN_MOVED_FROM still waiting for its TO.
std::map<uint32_t, HeldMove> gHeld;

uint32
inotify_mask(uint32 flags)
{
	uint32 mask = 0;
	if ((flags & kNameFlags) != 0) {
		mask |= IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF;
	}
	if ((flags & (kStatFlags | B_WATCH_ATTR)) != 0)
		mask |= IN_ATTRIB | IN_MODIFY | IN_CLOSE_WRITE;
	if (mask != 0)
		mask |= IN_DONT_FOLLOW;
	return mask;
}

uint32
mask_for_node_locked(dev_t device, ino_t node)
{
	uint32 mask = 0;
	for (const Listener& listener : gListeners) {
		if (listener.device == device && listener.node == node)
			mask |= inotify_mask(listener.flags);
	}
	return mask;
}

void
drop_watch_locked(std::map<int, Watch>::iterator it)
{
	if (gInotify >= 0 && it->second.wd >= 0)
		inotify_rm_watch(gInotify, it->second.wd);
	gDocState.erase(it->second.wd);
	gWatches.erase(it);
}

// The listing a document watch compares against.
void
prime_doc_listing(const std::string& path, DocState* state)
{
	std::vector<VfsEntry> now;
	state->entries.clear();
	if (vfs_list_path(path, &now) == B_OK) {
		for (const VfsEntry& entry : now)
			state->entries[entry.name] = entry;
	}
	state->listed = true;
}

// The size a watched document node compares against.
void
prime_doc_size(const std::string& path, DocState* state)
{
	struct stat st;
	state->size = vfs_stat_path(path, &st) == B_OK ? st.st_size : 0;
	state->sized = true;
}

// Takes what the mask asks for and has not been taken yet.
void
prime_doc_locked(const Watch& watch, uint32 mask)
{
	DocState& state = gDocState[watch.wd];
	if ((mask & IN_CREATE) != 0 && !state.listed)
		prime_doc_listing(watch.path, &state);
	if ((mask & IN_MODIFY) != 0 && !state.sized)
		prime_doc_size(watch.path, &state);
}

void
refresh_watch_locked(dev_t device, ino_t node)
{
	if (node == static_cast<ino_t>(-1))
		return;
	uint32 mask = mask_for_node_locked(device, node);
	for (auto it = gWatches.begin(); it != gWatches.end(); ++it) {
		if (it->second.dev != device || it->second.ino != node)
			continue;
		if (mask == 0) {
			drop_watch_locked(it);
			return;
		}
		if (it->second.document) {
			prime_doc_locked(it->second, mask);
			return;
		}
		int wd = inotify_add_watch(gInotify, it->second.path.c_str(), mask);
		if (wd >= 0) {
			Watch watch = it->second;
			if (wd != watch.wd) {
				gWatches.erase(it);
				watch.wd = wd;
				gWatches[wd] = watch;
			}
		}
		return;
	}
}

std::string
child_path(const std::string& dir, const std::string& name)
{
	if (name.empty())
		return dir;
	if (dir == "/")
		return "/" + name;
	return dir + "/" + name;
}

// A document path (/users, /shared, /sandboxes) is named by its FileTree
// node, the same (vfs_node_dev, id) that BEntry and readdir give Tracker.
// lstat would give the FUSE inode, which no entry_ref uses.
bool
stat_node(const std::string& path, dev_t* device, ino_t* node)
{
	struct stat st;
	if (vfs_document_path(path)) {
		if (vfs_stat_path(path, &st) != B_OK)
			return false;
		*device = st.st_dev;
		*node = st.st_ino;
		return true;
	}
	if (lstat(path.c_str(), &st) != 0)
		return false;
	*device = st.st_dev;
	*node = st.st_ino;
	return true;
}

// Events go out as KMessages, as Kanso's kernel node monitor sends them.
// BLooper converts the 'KMSG' wire format with MessageAdapter, so this
// library never builds the BMessage format itself.

// Wire -1 is (dev_t)-1. Any other dev_t that does not come back unchanged
// is not a volume we may deliver.
bool
WireDevice(dev_t device, int32_t* wire)
{
	if (device > static_cast<dev_t>(0xffffffffu))
		return false;
	int32_t value = static_cast<int32_t>(static_cast<uint32_t>(device));
	dev_t back = value == -1
		? static_cast<dev_t>(-1)
		: static_cast<dev_t>(static_cast<uint32_t>(value));
	if (back != device)
		return false;
	*wire = value;
	return true;
}

bool
AddDevice(KMessage* message, const char* name, dev_t device, bool sentinelOk)
{
	if (sentinelOk && device == static_cast<dev_t>(-1))
		return message->AddInt32(name, -1) == B_OK;
	int32_t wire = 0;
	if (!WireDevice(device, &wire)) {
		fprintf(stderr,
			"node_monitor: dev_t %llu does not fit in an int32; not delivering\n",
			static_cast<unsigned long long>(device));
		return false;
	}
	return message->AddInt32(name, wire) == B_OK;
}

bool
AddInode(KMessage* message, const char* name, ino_t inode)
{
	if (static_cast<uint64_t>(inode) > static_cast<uint64_t>(INT64_MAX)) {
		fprintf(stderr,
			"node_monitor: inode does not fit in an int64; not delivering\n");
		return false;
	}
	return message->AddInt64(name, static_cast<int64>(inode)) == B_OK;
}

bool
BuildEvent(const NodeMonitorEvent& event, KMessage* message)
{
	if (message->AddInt32("opcode", event.opcode) != B_OK)
		return false;
	switch (event.opcode) {
		case B_DEVICE_MOUNTED:
			return AddDevice(message, "new device", event.new_device, false)
				&& AddDevice(message, "device", event.device, true)
				&& AddInode(message, "directory", event.directory);
		case B_DEVICE_UNMOUNTED:
			return AddDevice(message, "device", event.device, false);
		case B_ENTRY_CREATED:
			return AddDevice(message, "device", event.device, false)
				&& AddInode(message, "directory", event.directory)
				&& AddInode(message, "node", event.node)
				&& message->AddString("name", event.name.c_str()) == B_OK;
		case B_ENTRY_REMOVED:
			return AddDevice(message, "device", event.device, false)
				&& AddInode(message, "node", event.node)
				&& (event.directory == 0
					|| AddInode(message, "directory", event.directory))
				&& message->AddString("name", event.name.c_str()) == B_OK;
		case B_ENTRY_MOVED:
			return AddDevice(message, "device", event.device, false)
				&& AddInode(message, "from directory", event.from_directory)
				&& AddInode(message, "to directory", event.to_directory)
				&& AddDevice(message, "node device", event.node_device, false)
				&& AddInode(message, "node", event.node)
				&& message->AddString("from name", event.from_name.c_str()) == B_OK
				&& message->AddString("name", event.name.c_str()) == B_OK;
		case B_STAT_CHANGED:
			return AddDevice(message, "device", event.device, false)
				&& AddInode(message, "node", event.node)
				&& message->AddInt32("fields",
					static_cast<int32>(event.stat_fields)) == B_OK;
		case B_ATTR_CHANGED:
			// inotify cannot name the attribute. Omitting "attr" makes
			// Tracker refresh the node. A local write sets event.attr.
			return AddDevice(message, "device", event.device, false)
				&& (event.directory == 0
					|| AddInode(message, "directory", event.directory))
				&& AddInode(message, "node", event.node)
				&& message->AddInt32("cause", event.cause) == B_OK
				&& (event.attr.empty()
					|| message->AddString("attr", event.attr.c_str()) == B_OK);
		default:
			return true;
	}
}

void
deliver(const NodeMonitorEvent& event)
{
	if (event.port >= 0) {
		char buffer[1024];
		KMessage message;
		if (message.SetTo(buffer, sizeof(buffer), B_NODE_MONITOR) == B_OK
			&& BuildEvent(event, &message)) {
			// Timeout 0 is a poll: a full queue drops the event instead of
			// stalling the watcher thread.
			message.SendTo(event.port, static_cast<int32>(event.token), -1, -1,
				0);
		}
	}
	std::lock_guard<std::mutex> guard(gSinkLock);
	gSink->OnNodeEvent(event);
}

void
ParentOf(const std::string& point, dev_t* device, ino_t* inode)
{
	std::string path = point;
	while (path.size() > 1 && path.back() == '/')
		path.pop_back();
	if (path.empty() || path == "/") {
		*device = static_cast<dev_t>(-1);
		*inode = 0;
		return;
	}
	size_t slash = path.rfind('/');
	std::string parent;
	if (slash == std::string::npos)
		parent.clear();
	else if (slash == 0)
		parent = "/";
	else
		parent = path.substr(0, slash);
	struct stat st;
	if (parent.empty() || stat(parent.c_str(), &st) != 0) {
		*device = static_cast<dev_t>(-1);
		*inode = 0;
		return;
	}
	*device = st.st_dev;
	*inode = st.st_ino;
}

bool
SnapHas(const std::vector<MountSnap>& list, dev_t device)
{
	for (const MountSnap& item : list) {
		if (item.dev == device)
			return true;
	}
	return false;
}

std::vector<NodeMonitorEvent>
DiffMounts(const std::vector<MountSnap>& previous, const std::vector<MountSnap>& next)
{
	std::vector<NodeMonitorEvent> events;
	for (const MountSnap& item : next) {
		if (SnapHas(previous, item.dev))
			continue;
		NodeMonitorEvent event;
		event.opcode = B_DEVICE_MOUNTED;
		event.new_device = item.dev;
		ParentOf(item.point, &event.device, &event.directory);
		events.push_back(event);
	}
	for (const MountSnap& item : previous) {
		if (SnapHas(next, item.dev))
			continue;
		NodeMonitorEvent event;
		event.opcode = B_DEVICE_UNMOUNTED;
		event.device = item.dev;
		events.push_back(event);
	}
	return events;
}

void
PublishMounts(const std::vector<NodeMonitorEvent>& raw)
{
	if (raw.empty())
		return;
	std::vector<Listener> listeners;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (const Listener& listener : gListeners) {
			if ((listener.flags & B_WATCH_MOUNT) != 0)
				listeners.push_back(listener);
		}
	}
	for (const NodeMonitorEvent& proto : raw) {
		for (const Listener& listener : listeners) {
			NodeMonitorEvent event = proto;
			event.port = listener.port;
			event.token = listener.token;
			deliver(event);
		}
	}
}

std::vector<MountSnap>
SnapsFromListed(const std::vector<ListedVolume>& listed)
{
	std::vector<MountSnap> snaps;
	snaps.reserve(listed.size());
	for (const ListedVolume& item : listed) {
		MountSnap snap;
		snap.dev = item.dev;
		snap.point = item.point;
		snaps.push_back(snap);
	}
	return snaps;
}

void
StoreBaselineLocked(const std::vector<MountSnap>& next)
{
	gMountBaseline = next;
	gMountBaselineReady = true;
}

void
PollMounts()
{
	if (gMountInfoFd < 0)
		return;
	std::vector<ListedVolume> listed;
	if (!list_unique_volumes(&listed))
		return;
	std::vector<MountSnap> next = SnapsFromListed(listed);
	std::vector<NodeMonitorEvent> raw;
	{
		std::lock_guard<std::mutex> guard(gLock);
		if (gMountOverride)
			return;
		if (gMountBaselineReady)
			raw = DiffMounts(gMountBaseline, next);
		StoreBaselineLocked(next);
	}
	PublishMounts(raw);
}

void
SnapshotBaselineLocked()
{
	if (gMountBaselineReady || gMountOverride)
		return;
	std::vector<ListedVolume> listed;
	if (!list_unique_volumes_for_monitor(&listed))
		return;
	StoreBaselineLocked(SnapsFromListed(listed));
}

// The folder Tracker is watching, when this process has seen the file.
// gLock is not held across stat_node: that takes gRpc, and gLock is first.
bool
parent_of_node(dev_t device, ino_t node, dev_t* parentDevice, ino_t* parentNode)
{
	*parentDevice = static_cast<dev_t>(-1);
	*parentNode = 0;
	std::string path;
	if (resolve_node(device, node, path) != B_OK)
		return false;
	std::string parent = parent_path(path);
	if (parent == path)
		return false;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (const auto& item : gWatches) {
			if (item.second.path != parent)
				continue;
			*parentDevice = item.second.dev;
			*parentNode = item.second.ino;
			return *parentNode != 0;
		}
	}
	return stat_node(parent, parentDevice, parentNode) && *parentNode != 0;
}

void
note_local_attr(dev_t device, ino_t node, const char* name, int32 cause)
{
	if (name == nullptr || name[0] == '\0' || node == 0)
		return;
	dev_t parentDevice = static_cast<dev_t>(-1);
	ino_t parentNode = 0;
	bool haveParent = parent_of_node(device, node, &parentDevice, &parentNode);
	std::vector<NodeMonitorEvent> batch;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (const Listener& listener : gListeners) {
			bool onNode = listener.device == device && listener.node == node
				&& (listener.flags & B_WATCH_ATTR) != 0;
			bool onFolder = haveParent
				&& listener.device == parentDevice
				&& listener.node == parentNode
				&& (listener.flags & B_WATCH_ATTR) != 0
				&& (listener.flags & B_WATCH_CHILDREN) != 0;
			if (!onNode && !onFolder)
				continue;
			NodeMonitorEvent event;
			event.opcode = B_ATTR_CHANGED;
			event.device = device;
			event.node = node;
			event.directory = haveParent ? parentNode : 0;
			event.cause = cause;
			event.attr = name;
			event.port = listener.port;
			event.token = listener.token;
			batch.push_back(event);
		}
	}
	for (const NodeMonitorEvent& event : batch)
		deliver(event);
}

void
fanout(const Watch& watch, NodeMonitorEvent proto, bool child, uint32 kindFlags)
{
	std::vector<NodeMonitorEvent> batch;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (const Listener& listener : gListeners) {
			if (listener.device != watch.dev || listener.node != watch.ino)
				continue;
			if (child && (listener.flags & kNameFlags) == 0)
				continue;
			if (kindFlags != 0 && (listener.flags & kindFlags) == 0)
				continue;
			proto.device = watch.dev;
			proto.port = listener.port;
			proto.token = listener.token;
			batch.push_back(proto);
		}
	}
	for (const NodeMonitorEvent& event : batch)
		deliver(event);
}

bool
copy_watch(int wd, Watch* watch)
{
	std::lock_guard<std::mutex> guard(gLock);
	auto it = gWatches.find(wd);
	if (it == gWatches.end())
		return false;
	*watch = it->second;
	return true;
}

void
emit_created(const Watch& watch, const std::string& name)
{
	NodeMonitorEvent event;
	event.opcode = B_ENTRY_CREATED;
	event.directory = watch.ino;
	event.name = name;
	event.node_device = watch.dev;
	stat_node(child_path(watch.path, name), &event.node_device, &event.node);
	fanout(watch, event, true, 0);
}

void
emit_removed(const Watch& watch, const std::string& name, bool self)
{
	NodeMonitorEvent event;
	event.opcode = B_ENTRY_REMOVED;
	event.name = name;
	event.node_device = watch.dev;
	if (self) {
		event.node = watch.ino;
		event.directory = 0;
		fanout(watch, event, true, 0);
		return;
	}
	event.directory = watch.ino;
	// The entry is usually already gone. Its node is the one cached when
	// it was listed or opened, so Tracker can find the pose to remove.
	std::string path = child_path(watch.path, name);
	if (!stat_node(path, &event.node_device, &event.node)) {
		event.node_device = watch.dev;
		cached_node_for_path(path, watch.dev, &event.node);
	}
	fanout(watch, event, true, 0);
}

void
emit_moved(const Watch& fromWatch, const std::string& fromName,
	const Watch& toWatch, const std::string& toName)
{
	NodeMonitorEvent event;
	event.opcode = B_ENTRY_MOVED;
	event.from_directory = fromWatch.ino;
	event.to_directory = toWatch.ino;
	event.directory = toWatch.ino;
	event.from_name = fromName;
	event.name = toName;
	event.node_device = toWatch.dev;
	stat_node(child_path(toWatch.path, toName), &event.node_device, &event.node);
	fanout(fromWatch, event, true, 0);
	if (toWatch.wd != fromWatch.wd)
		fanout(toWatch, event, true, 0);
}

void
emit_attrib(const Watch& watch, const std::string& name)
{
	bool child = !name.empty();
	NodeMonitorEvent statEvent;
	statEvent.opcode = B_STAT_CHANGED;
	statEvent.directory = child ? watch.ino : 0;
	statEvent.node = child ? 0 : watch.ino;
	statEvent.name = name;
	statEvent.node_device = watch.dev;
	statEvent.stat_fields = B_STAT_MODIFICATION_TIME | B_STAT_CHANGE_TIME;
	if (child)
		stat_node(child_path(watch.path, name), &statEvent.node_device, &statEvent.node);
	fanout(watch, statEvent, child, kStatFlags);

	NodeMonitorEvent attrEvent = statEvent;
	attrEvent.opcode = B_ATTR_CHANGED;
	attrEvent.stat_fields = 0;
	attrEvent.cause = B_ATTR_CHANGED;
	fanout(watch, attrEvent, child, B_WATCH_ATTR);
}

void
emit_modify(const Watch& watch, const std::string& name)
{
	bool child = !name.empty();
	NodeMonitorEvent event;
	event.opcode = B_STAT_CHANGED;
	event.directory = child ? watch.ino : 0;
	event.node = child ? 0 : watch.ino;
	event.name = name;
	event.node_device = watch.dev;
	event.stat_fields = B_STAT_SIZE;
	if (child)
		stat_node(child_path(watch.path, name), &event.node_device, &event.node);
	fanout(watch, event, child, kStatFlags);
}

// Document events carry the node from the listing, so a removed entry
// still names the pose Tracker has to drop.
void
emit_doc_created(const Watch& watch, const VfsEntry& entry)
{
	NodeMonitorEvent event;
	event.opcode = B_ENTRY_CREATED;
	event.directory = watch.ino;
	event.name = entry.name;
	event.node_device = watch.dev;
	event.node = static_cast<ino_t>(entry.id);
	fanout(watch, event, true, 0);
}

void
emit_doc_removed(const Watch& watch, const VfsEntry& entry)
{
	NodeMonitorEvent event;
	event.opcode = B_ENTRY_REMOVED;
	event.directory = watch.ino;
	event.name = entry.name;
	event.node_device = watch.dev;
	event.node = static_cast<ino_t>(entry.id);
	fanout(watch, event, true, 0);
}

void
emit_doc_moved(const Watch& fromWatch, const VfsEntry& from,
	const Watch& toWatch, const VfsEntry& to)
{
	NodeMonitorEvent event;
	event.opcode = B_ENTRY_MOVED;
	event.from_directory = fromWatch.ino;
	event.to_directory = toWatch.ino;
	event.directory = toWatch.ino;
	event.from_name = from.name;
	event.name = to.name;
	event.node_device = toWatch.dev;
	event.node = static_cast<ino_t>(to.id);
	fanout(fromWatch, event, true, 0);
	if (toWatch.wd != fromWatch.wd)
		fanout(toWatch, event, true, 0);
}

struct DocChange {
	Watch watch;
	VfsEntry entry;
	bool paired = false;
};

// Lists one watched document folder and records what left and arrived.
void
diff_doc_folder(const Watch& watch, std::vector<DocChange>* gone,
	std::vector<DocChange>* added)
{
	std::vector<VfsEntry> now;
	if (vfs_list_path(watch.path, &now) != B_OK)
		return;
	std::map<std::string, VfsEntry> next;
	for (const VfsEntry& entry : now)
		next[entry.name] = entry;
	std::map<std::string, VfsEntry> previous;
	{
		std::lock_guard<std::mutex> guard(gLock);
		auto it = gDocState.find(watch.wd);
		if (it == gDocState.end() || !it->second.listed)
			return;
		previous.swap(it->second.entries);
		it->second.entries = next;
	}
	for (const auto& item : previous) {
		auto found = next.find(item.first);
		if (found == next.end() || found->second.id != item.second.id)
			gone->push_back(DocChange{watch, item.second, false});
	}
	for (const auto& item : next) {
		auto found = previous.find(item.first);
		if (found == previous.end() || found->second.id != item.second.id)
			added->push_back(DocChange{watch, item.second, false});
	}
}

// true when a watched document node changed size since the last check.
bool
doc_size_changed(const Watch& watch)
{
	struct stat st;
	if (vfs_stat_path(watch.path, &st) != B_OK)
		return false;
	std::lock_guard<std::mutex> guard(gLock);
	auto it = gDocState.find(watch.wd);
	if (it == gDocState.end() || !it->second.sized)
		return false;
	bool changed = it->second.size != st.st_size;
	it->second.size = st.st_size;
	return changed;
}

// Pairs each left entry with an arrived one of the same node as a move.
// The rest are plain removals and creations.
void
publish_doc_changes(std::vector<DocChange>& gone, std::vector<DocChange>& added)
{
	for (DocChange& left : gone) {
		for (DocChange& arrived : added) {
			if (arrived.paired || arrived.entry.id != left.entry.id)
				continue;
			emit_doc_moved(left.watch, left.entry, arrived.watch, arrived.entry);
			left.paired = true;
			arrived.paired = true;
			break;
		}
	}
	for (const DocChange& left : gone) {
		if (!left.paired)
			emit_doc_removed(left.watch, left.entry);
	}
	for (const DocChange& arrived : added) {
		if (!arrived.paired)
			emit_doc_created(arrived.watch, arrived.entry);
	}
}

// Watcher thread: when FileTree's counter moved, compare every document
// watch with what it last saw.
void
scan_documents()
{
	uint64_t count = 0;
	if (!vfs_change_count(&count))
		return;
	if (gDocCountReady && count == gDocCount)
		return;
	gDocCount = count;
	gDocCountReady = true;
	std::vector<std::pair<Watch, uint32>> watches;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (const auto& item : gWatches) {
			if (item.second.document) {
				watches.push_back(std::make_pair(item.second,
					mask_for_node_locked(item.second.dev, item.second.ino)));
			}
		}
	}
	std::vector<DocChange> gone;
	std::vector<DocChange> added;
	std::vector<Watch> resized;
	for (const auto& item : watches) {
		if ((item.second & IN_CREATE) != 0)
			diff_doc_folder(item.first, &gone, &added);
		if ((item.second & IN_MODIFY) != 0 && doc_size_changed(item.first))
			resized.push_back(item.first);
	}
	publish_doc_changes(gone, added);
	for (const Watch& watch : resized)
		emit_modify(watch, std::string());
}

struct RawEvent {
	int wd = -1;
	uint32 mask = 0;
	uint32 cookie = 0;
	std::string name;
};

void
forget_wd_locked(int wd)
{
	auto it = gWatches.find(wd);
	if (it != gWatches.end())
		gWatches.erase(it);
}

void
flush_unmatched(const std::vector<RawEvent>& batch)
{
	std::map<uint32_t, bool> matched;
	for (const RawEvent& event : batch) {
		if ((event.mask & IN_MOVED_TO) != 0 && event.cookie != 0)
			matched[event.cookie] = true;
	}
	for (auto it = gHeld.begin(); it != gHeld.end();) {
		if (matched[it->first]) {
			++it;
			continue;
		}
		Watch watch;
		if (copy_watch(it->second.wd, &watch))
			emit_removed(watch, it->second.name, false);
		it = gHeld.erase(it);
	}
}

void
handle_batch(const std::vector<RawEvent>& batch)
{
	flush_unmatched(batch);
	for (const RawEvent& event : batch) {
		if ((event.mask & IN_Q_OVERFLOW) != 0)
			continue;
		if ((event.mask & IN_IGNORED) != 0) {
			std::lock_guard<std::mutex> guard(gLock);
			forget_wd_locked(event.wd);
			continue;
		}
		Watch watch;
		if (!copy_watch(event.wd, &watch))
			continue;

		if ((event.mask & IN_MOVED_FROM) != 0 && event.cookie != 0) {
			auto previous = gHeld.find(event.cookie);
			if (previous != gHeld.end()) {
				Watch oldWatch;
				if (copy_watch(previous->second.wd, &oldWatch))
					emit_removed(oldWatch, previous->second.name, false);
				gHeld.erase(previous);
			}
			HeldMove held;
			held.wd = event.wd;
			held.cookie = event.cookie;
			held.name = event.name;
			gHeld[event.cookie] = held;
			continue;
		}
		if ((event.mask & IN_MOVED_TO) != 0 && event.cookie != 0) {
			auto from = gHeld.find(event.cookie);
			if (from != gHeld.end()) {
				Watch fromWatch;
				bool haveFrom = copy_watch(from->second.wd, &fromWatch);
				std::string fromName = from->second.name;
				gHeld.erase(from);
				if (haveFrom)
					emit_moved(fromWatch, fromName, watch, event.name);
				else
					emit_created(watch, event.name);
			} else {
				emit_created(watch, event.name);
			}
			continue;
		}
		if ((event.mask & IN_CREATE) != 0)
			emit_created(watch, event.name);
		else if ((event.mask & IN_DELETE_SELF) != 0)
			emit_removed(watch, std::string(), true);
		else if ((event.mask & IN_DELETE) != 0 || (event.mask & IN_MOVED_FROM) != 0)
			emit_removed(watch, event.name, false);
		else if ((event.mask & IN_ATTRIB) != 0)
			emit_attrib(watch, event.name);
		else if ((event.mask & (IN_MODIFY | IN_CLOSE_WRITE)) != 0)
			emit_modify(watch, event.name);
	}
}

void
drain_inotify()
{
	char buffer[64 * 1024];
	for (;;) {
		ssize_t length = read(gInotify, buffer, sizeof(buffer));
		if (length < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		if (length == 0)
			return;
		std::vector<RawEvent> batch;
		size_t offset = 0;
		while (offset + sizeof(inotify_event) <= static_cast<size_t>(length)) {
			auto* kernel = reinterpret_cast<inotify_event*>(buffer + offset);
			size_t step = sizeof(inotify_event) + kernel->len;
			if (offset + step > static_cast<size_t>(length))
				break;
			RawEvent event;
			event.wd = kernel->wd;
			event.mask = kernel->mask;
			event.cookie = kernel->cookie;
			if (kernel->len > 0)
				event.name = kernel->name;
			batch.push_back(event);
			offset += step;
		}
		if (!batch.empty())
			handle_batch(batch);
	}
}

void*
watcher_main(void*)
{
	while (!gStop.load()) {
		struct pollfd fds[3];
		fds[0].fd = gInotify;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		fds[1].fd = gEventFd;
		fds[1].events = POLLIN;
		fds[1].revents = 0;
		nfds_t count = 2;
		if (gMountInfoFd >= 0) {
			fds[2].fd = gMountInfoFd;
			fds[2].events = POLLPRI;
			fds[2].revents = 0;
			count = 3;
		}
		int ready = poll(fds, count, gHaveDocs.load() ? kDocPollMs : -1);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if ((fds[1].revents & POLLIN) != 0) {
			uint64_t value = 0;
			ssize_t n = read(gEventFd, &value, sizeof(value));
			(void)n;
			if (gStop.load())
				break;
		}
		if ((fds[0].revents & POLLIN) != 0)
			drain_inotify();
		if (count == 3 && (fds[2].revents & (POLLPRI | POLLERR)) != 0)
			PollMounts();
		if (gHaveDocs.load())
			scan_documents();
	}
	return nullptr;
}

void
wake_watcher()
{
	if (gEventFd < 0)
		return;
	uint64_t one = 1;
	ssize_t n = write(gEventFd, &one, sizeof(one));
	(void)n;
}

void
shutdown_node_monitor()
{
	pthread_t thread;
	bool live = false;
	{
		std::lock_guard<std::mutex> guard(gLock);
		if (!gThreadLive)
			return;
		gStop.store(true);
		wake_watcher();
		thread = gThread;
		live = true;
		gThreadLive = false;
	}
	if (live)
		pthread_join(thread, nullptr);
	std::lock_guard<std::mutex> guard(gLock);
	if (gInotify >= 0)
		close(gInotify);
	if (gEventFd >= 0)
		close(gEventFd);
	if (gMountInfoFd >= 0)
		close(gMountInfoFd);
	gInotify = -1;
	gEventFd = -1;
	gMountInfoFd = -1;
	gMountOpenFailed = false;
	gMountOverride = false;
	gMountBaselineReady = false;
	gMountBaseline.clear();
	gReady = false;
	gWatches.clear();
	gDocState.clear();
	gHaveDocs.store(false);
	gDocCountReady = false;
	gListeners.clear();
	gHeld.clear();
}

extern "C" void
kanso_fs_shutdown_node_monitor()
{
	shutdown_node_monitor();
}

status_t
ensure_started_locked()
{
	if (gReady)
		return B_OK;
	gInotify = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	if (gInotify < 0)
		return posix_status();
	gEventFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (gEventFd < 0) {
		int error = errno;
		close(gInotify);
		gInotify = -1;
		return posix_status(error);
	}
	gStop.store(false);
	// Snapshot before the thread's first poll. mounts_poll returns
	// POLLPRI|POLLERR on the first call; the diff against this baseline
	// is empty unless a mount landed in between.
	if (gMountInfoFd < 0 && !gMountOpenFailed) {
		gMountInfoFd = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
		if (gMountInfoFd < 0) {
			gMountOpenFailed = true;
			fprintf(stderr,
				"node_monitor: cannot watch /proc/self/mountinfo: %s\n",
				strerror(errno));
		}
	}
	SnapshotBaselineLocked();
	int rc = pthread_create(&gThread, nullptr, watcher_main, nullptr);
	if (rc != 0) {
		close(gInotify);
		close(gEventFd);
		if (gMountInfoFd >= 0)
			close(gMountInfoFd);
		gInotify = -1;
		gEventFd = -1;
		gMountInfoFd = -1;
		errno = rc;
		return posix_status();
	}
	gThreadLive = true;
	gReady = true;
	atexit(kanso_fs_shutdown_node_monitor);
	return B_OK;
}

status_t
add_watch_locked(dev_t device, ino_t node, const std::string& path, uint32 mask)
{
	if (vfs_document_path(path)) {
		Watch watch;
		watch.wd = gNextDocWd--;
		watch.path = path;
		watch.dev = device;
		watch.ino = node;
		watch.document = true;
		gWatches[watch.wd] = watch;
		prime_doc_locked(watch, mask);
		gHaveDocs.store(true);
		wake_watcher();
		return B_OK;
	}
	int wd = inotify_add_watch(gInotify, path.c_str(), mask);
	if (wd < 0)
		return posix_status();
	Watch watch;
	watch.wd = wd;
	watch.path = path;
	watch.dev = device;
	watch.ino = node;
	gWatches[wd] = watch;
	return B_OK;
}

void
set_node_monitor_sink(NodeMonitorSink* sink)
{
	std::lock_guard<std::mutex> guard(gSinkLock);
	gSink = sink != nullptr ? sink : &gNoop;
}

void
testing_set_mounts(const std::vector<NodeMonitorTestMount>& mounts)
{
	std::vector<MountSnap> next;
	next.reserve(mounts.size());
	for (const NodeMonitorTestMount& item : mounts) {
		MountSnap snap;
		snap.dev = item.device;
		snap.point = item.mount_point;
		next.push_back(snap);
	}
	std::vector<NodeMonitorEvent> raw;
	{
		std::lock_guard<std::mutex> guard(gLock);
		if (gMountBaselineReady)
			raw = DiffMounts(gMountBaseline, next);
		StoreBaselineLocked(next);
		gMountOverride = true;
	}
	PublishMounts(raw);
}

void
testing_reset_mounts()
{
	std::vector<ListedVolume> listed;
	bool ok = list_unique_volumes(&listed);
	std::lock_guard<std::mutex> guard(gLock);
	gMountOverride = false;
	if (!ok)
		return;
	StoreBaselineLocked(SnapsFromListed(listed));
}

}  // namespace fs
}  // namespace kanso

extern "C" status_t
_kern_start_watching(dev_t device, ino_t node, uint32 flags, port_id port, uint32 token)
{
	if (flags == 0)
		return B_BAD_VALUE;

	std::lock_guard<std::mutex> guard(kanso::fs::gLock);
	status_t error = kanso::fs::ensure_started_locked();
	if (error != B_OK)
		return error;

	bool volume = node == static_cast<ino_t>(-1);
	std::string path;
	if (!volume) {
		error = kanso::fs::resolve_node(device, node, path);
		if (error != B_OK)
			return error;
	}

	for (kanso::fs::Listener& listener : kanso::fs::gListeners) {
		if (listener.device == device && listener.node == node
			&& listener.port == port && listener.token == token) {
			listener.flags = flags;
			if (!volume)
				kanso::fs::refresh_watch_locked(device, node);
			return B_OK;
		}
	}

	if (!volume) {
		uint32 mask = kanso::fs::mask_for_node_locked(device, node)
			| kanso::fs::inotify_mask(flags);
		if (mask != 0) {
			bool exists = false;
			for (const auto& item : kanso::fs::gWatches) {
				if (item.second.dev == device && item.second.ino == node) {
					exists = true;
					break;
				}
			}
			if (!exists) {
				error = kanso::fs::add_watch_locked(device, node, path, mask);
				if (error != B_OK)
					return error;
			} else {
				kanso::fs::Listener pending;
				pending.device = device;
				pending.node = node;
				pending.flags = flags;
				pending.port = port;
				pending.token = token;
				kanso::fs::gListeners.push_back(pending);
				kanso::fs::refresh_watch_locked(device, node);
				return B_OK;
			}
		}
	}

	kanso::fs::Listener listener;
	listener.device = device;
	listener.node = node;
	listener.flags = flags;
	listener.port = port;
	listener.token = token;
	kanso::fs::gListeners.push_back(listener);
	return B_OK;
}

extern "C" status_t
_kern_stop_watching(dev_t device, ino_t node, port_id port, uint32 token)
{
	std::lock_guard<std::mutex> guard(kanso::fs::gLock);
	if (!kanso::fs::gReady)
		return B_OK;
	std::vector<kanso::fs::Listener> kept;
	for (const kanso::fs::Listener& listener : kanso::fs::gListeners) {
		if (listener.device == device && listener.node == node
			&& listener.port == port && listener.token == token)
			continue;
		kept.push_back(listener);
	}
	kanso::fs::gListeners.swap(kept);
	kanso::fs::refresh_watch_locked(device, node);
	return B_OK;
}

extern "C" status_t
_kern_stop_notifying(port_id port, uint32 token)
{
	std::lock_guard<std::mutex> guard(kanso::fs::gLock);
	if (!kanso::fs::gReady)
		return B_OK;
	std::vector<std::pair<dev_t, ino_t>> touched;
	std::vector<kanso::fs::Listener> kept;
	for (const kanso::fs::Listener& listener : kanso::fs::gListeners) {
		if (listener.port == port && listener.token == token) {
			touched.push_back(std::make_pair(listener.device, listener.node));
			continue;
		}
		kept.push_back(listener);
	}
	kanso::fs::gListeners.swap(kept);
	for (const auto& item : touched)
		kanso::fs::refresh_watch_locked(item.first, item.second);
	return B_OK;
}
