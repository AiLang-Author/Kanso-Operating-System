// kanso-jaild: builds every jail (JAIL-001).
//
// Init starts it at boot, as root, through the machine service table. It
// listens on the abstract socket @kanso/init/jail and forks one
// construction worker per connection. The listener parses nothing.
//
// A worker:
//   1. checks the peer: the active session's uid, a process of that
//      session's apps cgroup, in the host mount namespace;
//   2. reads LAUNCH <id>, ARG <text>..., END and finds the catalog row.
//      A CLI <package>, ARG, CWD, ENV, CMD, END request is a command-line
//      package: the pty slave arrives with the bytes, and the program is
//      the package blob, not the catalog binary;
//   3. makes the jail cgroup beside the session's apps cgroup and loads
//      the internet fence for it (jail_fence.h);
//   4. unshares PID, IPC and UTS namespaces and forks the reaper.
// The reaper is PID 1 of the jail. It unshares its own mount namespace,
// builds the root from an allowlist on a fresh tmpfs, pivots into it,
// forks the program, drops to the account, and waits. When the reaper
// exits every process in the jail dies.
//
// A catalog program row whose fourth field is "no" is the no-net
// profile. That launch keeps the host namespaces, including the
// network, skips pivot_root, and fexecve's after the no-net seccomp
// filter. The user's files stay visible.
//
// Every step fails closed: a failure ends the worker, and the program
// never starts. The worker reports to the client:
//   OK <host pid>      the program is running
//   ERR <errno> <why>  nothing was started
//   EXIT <status>      the jail ended (status as from waitpid)
// The client may send TERM; closing the connection kills the jail.

#include "jail_builtin.h"
#include "jail_fence.h"
#include "jail_gpu.h"
#include "jail_nonet.h"
#include "jail_share.h"
#include "kanso-jaild-cli.h"

#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr char kSocketName[] = "kanso/init/jail";
constexpr char kCatalog[] = "/run/kanso/sandboxes.tab";
constexpr char kActiveUid[] = "/run/kanso/active-uid";
constexpr char kJailDirs[] = "/run/kanso/jail";
constexpr char kCgroupRoot[] = "/sys/fs/cgroup/kanso";
constexpr char kGateInJail[] = "/run/kanso/gate";
constexpr size_t kMaxRequest = 65536;
constexpr size_t kMaxArgs = 64;
constexpr size_t kMaxArg = 4096;
constexpr char kPidsMax[] = "1024";
constexpr rlim_t kMaxFiles = 4096;

#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

struct Peer {
	pid_t pid = -1;
	uid_t uid = 0;
	gid_t gid = 0;
	int pidfd = -1;
};

// A folder of the account's FileTree home (its Downloads) shown inside the
// jail. fd is a detached copy of the folder's mount, cloned in the host
// mount namespace (open_tree): the reaper attaches it in the jail's own
// namespace with move_mount, so it never walks the kernel view outside
// the folder, where FileTree answers a jail nothing. A plain bind of a
// host-namespace path from the jail's namespace is EINVAL.
struct Share {
	std::string source;
	std::string target;
	bool write = false;
	int fd = -1;
};

struct Row {
	std::string id;
	std::string binary;
	std::string root;
	std::vector<Share> shares;
	bool no_net = false;
};

struct Account {
	uid_t uid = 0;
	gid_t gid = 0;
	std::string name;
};

struct Request {
	std::string id;
	std::vector<std::string> args;
};

// What the reaper needs to build the jail and start the program.
struct Plan {
	Row row;
	Account account;
	std::string home;      // host path of the account's jail home
	std::string tmp;       // host path of the account's jail tmp
	std::string newroot;   // host directory the jail tmpfs covers
	std::string cgroup;    // the jail cgroup
	std::string gate;      // host path of the gate's socket
	std::vector<std::string> args;
	kanso::jail::Gpu gpu;  // node is empty: no graphics card
};

void
Log(const char* format, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, format);
	vsnprintf(line, sizeof(line), format, ap);
	va_end(ap);
	fprintf(stderr, "[jaild] %s\n", line);
}

// --- small file helpers ---

bool
ReadText(const std::string& path, std::string* out, size_t cap = 65536)
{
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	out->clear();
	char buf[4096];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		out->append(buf, static_cast<size_t>(n));
		if (out->size() > cap) {
			close(fd);
			errno = EFBIG;
			return false;
		}
	}
	close(fd);
	return true;
}

bool
WriteText(const std::string& path, const std::string& text, mode_t mode)
{
	int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC
		| O_NOFOLLOW, mode);
	if (fd < 0)
		return false;
	const char* p = text.data();
	size_t left = text.size();
	while (left > 0) {
		ssize_t n = write(fd, p, left);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			return false;
		}
		p += n;
		left -= static_cast<size_t>(n);
	}
	return close(fd) == 0;
}

bool
WriteKnob(const std::string& dir, const char* knob, const char* value)
{
	std::string path = dir + "/" + knob;
	int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	ssize_t n = write(fd, value, strlen(value));
	close(fd);
	return n == static_cast<ssize_t>(strlen(value));
}

std::string
Trim(const std::string& text)
{
	size_t a = 0;
	size_t b = text.size();
	while (a < b && (text[a] == ' ' || text[a] == '\n' || text[a] == '\t'))
		a++;
	while (b > a && (text[b - 1] == ' ' || text[b - 1] == '\n'
			|| text[b - 1] == '\t'))
		b--;
	return text.substr(a, b - a);
}

std::vector<std::string>
Split(const std::string& text, char sep)
{
	std::vector<std::string> out;
	size_t start = 0;
	for (;;) {
		size_t at = text.find(sep, start);
		if (at == std::string::npos) {
			out.push_back(text.substr(start));
			return out;
		}
		out.push_back(text.substr(start, at - start));
		start = at + 1;
	}
}

bool
Under(const std::string& path, const std::string& dir)
{
	return path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0
		&& path[dir.size()] == '/' && path.find("/..") == std::string::npos;
}

// Directories, made one component at a time, owned by root.
bool
MakeDirs(const std::string& path, mode_t mode)
{
	if (path.empty() || path[0] != '/')
		return false;
	for (size_t at = 1; at <= path.size(); at++) {
		if (at != path.size() && path[at] != '/')
			continue;
		std::string part = path.substr(0, at);
		if (mkdir(part.c_str(), mode) != 0 && errno != EEXIST)
			return false;
	}
	return true;
}

// --- the worker's checks ---

bool
PeerOf(int conn, Peer* peer, std::string* why)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);
	if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
		*why = "no peer credentials";
		return false;
	}
	peer->pid = cred.pid;
	peer->uid = cred.uid;
	peer->gid = cred.gid;
	len = sizeof(peer->pidfd);
	if (getsockopt(conn, SOL_SOCKET, SO_PEERPIDFD, &peer->pidfd, &len) != 0) {
		*why = "no peer pidfd";
		return false;
	}
	return true;
}

// The peer is the signed-in account, a process Init started for that
// session, in the host mount namespace, and still the same process.
bool
PeerAllowed(const Peer& peer, std::string* why)
{
	std::string text;
	if (!ReadText(kActiveUid, &text)) {
		*why = "no active session";
		return false;
	}
	if (peer.uid == 0 || Trim(text) != std::to_string(peer.uid)) {
		*why = "peer is not the active account";
		return false;
	}
	std::string proc = "/proc/" + std::to_string(peer.pid);
	if (!ReadText(proc + "/cgroup", &text)) {
		*why = "peer cgroup unreadable";
		return false;
	}
	std::string want = "0::/kanso/session-" + std::to_string(peer.uid)
		+ "/apps";
	if (Trim(text) != want) {
		*why = "peer is not in its session's apps cgroup";
		return false;
	}
	struct stat mine;
	struct stat theirs;
	if (stat("/proc/self/ns/mnt", &mine) != 0
		|| stat((proc + "/ns/mnt").c_str(), &theirs) != 0
		|| mine.st_ino != theirs.st_ino || mine.st_dev != theirs.st_dev) {
		*why = "peer is not in the host mount namespace";
		return false;
	}
	// The pid read above is still the process that connected.
	if (syscall(SYS_pidfd_send_signal, peer.pidfd, 0, nullptr, 0) != 0) {
		*why = "peer exited";
		return false;
	}
	return true;
}

bool
ReadRequest(int conn, Request* request, std::string* why,
	const std::string& already)
{
	std::string text = already;
	char buf[4096];
	while (text.find("\nEND\n") == std::string::npos
		&& text.compare(0, 4, "END\n") != 0) {
		ssize_t n = read(conn, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			*why = "request ended early";
			return false;
		}
		text.append(buf, static_cast<size_t>(n));
		if (text.size() > kMaxRequest) {
			*why = "request too long";
			return false;
		}
	}
	std::vector<std::string> lines = Split(text, '\n');
	bool ended = false;
	for (const std::string& line : lines) {
		if (ended)
			break;
		if (line == "END") {
			ended = true;
		} else if (line.compare(0, 7, "LAUNCH ") == 0 && request->id.empty()) {
			request->id = line.substr(7);
		} else if (line.compare(0, 4, "ARG ") == 0) {
			if (request->args.size() >= kMaxArgs) {
				*why = "too many arguments";
				return false;
			}
			request->args.push_back(line.substr(4));
		} else {
			*why = "unknown request line";
			return false;
		}
	}
	if (!ended || request->id.empty()) {
		*why = "no LAUNCH line";
		return false;
	}
	return true;
}

// Arguments are data: a URL or a document name, never an option.
bool
ArgsAllowed(const std::vector<std::string>& args, std::string* why)
{
	for (const std::string& arg : args) {
		if (arg.empty() || arg.size() > kMaxArg || arg[0] == '-') {
			*why = "argument refused";
			return false;
		}
		for (unsigned char c : arg) {
			if (c < 0x20 || c == 0x7f) {
				*why = "argument has a control character";
				return false;
			}
		}
	}
	return true;
}

bool
IdAllowed(const std::string& id)
{
	if (id.empty() || id.size() > 48)
		return false;
	for (char c : id) {
		if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
			return false;
	}
	return true;
}

// The catalog row for id, with the shares that belong to account.
bool
FindRow(const std::string& id, const Account& account, Row* row,
	std::string* why)
{
	std::string text;
	if (!ReadText(kCatalog, &text)) {
		*why = "no catalog";
		return false;
	}
	const std::string own = "/users/" + account.name;
	bool found = false;
	row->no_net = false;
	for (const std::string& line : Split(text, '\n')) {
		if (line.empty() || line[0] == '#')
			continue;
		std::vector<std::string> f = Split(line, '\t');
		if (f.size() < 3 || f[0] != id)
			continue;
		if (f[1] == "@") {
			if (f.size() != 5 || (f[4] != "rw" && f[4] != "ro")) {
				*why = "broken share row";
				return false;
			}
			// Another account's folder is never this account's share.
			if (!Under(f[2], own) || !Under(f[3], "/root"))
				continue;
			row->shares.push_back({f[2], f[3], f[4] == "rw", -1});
			continue;
		}
		if (found || f[1].empty())
			continue;
		if (f.size() > 4 || (f.size() == 4 && f[3] != "yes" && f[3] != "no")) {
			*why = "catalog net field";
			return false;
		}
		row->id = f[0];
		row->binary = f[1];
		row->root = f[2];
		row->no_net = f.size() == 4 && f[3] == "no";
		found = true;
	}
	if (!found) {
		*why = "no catalog row with a program";
		return false;
	}
	if (row->binary[0] != '/' || row->root.size() < 2
		|| !Under(row->root, "/data/sandboxes")) {
		*why = "catalog row has a bad path";
		return false;
	}
	return true;
}

// Root owns the program and its directories; no account may write them
// (group write is allowed only for group root).
bool
ProgramTrusted(const std::string& binary, std::string* why)
{
	for (std::string path = binary; path.size() > 1;
			path = path.substr(0, path.rfind('/'))) {
		struct stat st;
		if (lstat(path.c_str(), &st) != 0) {
			*why = "program missing";
			return false;
		}
		if (path == binary && !S_ISREG(st.st_mode)) {
			*why = "program is not a regular file";
			return false;
		}
		bool groupWrite = (st.st_mode & S_IWGRP) != 0 && st.st_gid != 0;
		if (st.st_uid != 0 || (st.st_mode & S_IWOTH) != 0 || groupWrite) {
			*why = "program or a parent is writable by an account";
			return false;
		}
		if (path.rfind('/') == 0)
			break;
	}
	return true;
}

bool
AccountOf(uid_t uid, Account* account)
{
	struct passwd* pw = getpwuid(uid);
	if (pw == nullptr || pw->pw_name == nullptr)
		return false;
	account->uid = uid;
	account->gid = pw->pw_gid;
	account->name = pw->pw_name;
	return true;
}

// The account's private home and tmp under the sandbox root, owned by
// the account, readable by nobody else.
bool
PrepareTree(Plan* plan, std::string* why)
{
	std::string mine = plan->row.root + "/users/"
		+ std::to_string(plan->account.uid);
	plan->home = mine + "/home";
	plan->tmp = mine + "/tmp";
	for (const std::string& dir : {mine, plan->home, plan->tmp}) {
		if (!MakeDirs(dir, 0700)) {
			*why = "cannot make the account's jail tree";
			return false;
		}
		struct stat st;
		if (lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
			*why = "account jail tree is not a directory";
			return false;
		}
		if (chown(dir.c_str(), plan->account.uid, plan->account.gid) != 0
			|| chmod(dir.c_str(), 0700) != 0) {
			*why = "cannot own the account's jail tree";
			return false;
		}
	}
	for (Share& share : plan->row.shares) {
		share.fd = kanso::jail::OpenShare(AT_FDCWD, share.source.c_str(),
			plan->account.uid, !share.write, false);
		if (share.fd < 0) {
			*why = "share is not the account's folder";
			return false;
		}
	}
	return true;
}

bool
MakeCgroup(Plan* plan, std::string* why)
{
	std::string session = std::string(kCgroupRoot) + "/session-"
		+ std::to_string(plan->account.uid);
	plan->cgroup = session + "/jail-" + plan->row.id + "-"
		+ std::to_string(getpid());
	if (mkdir(plan->cgroup.c_str(), 0755) != 0) {
		*why = "cannot make the jail cgroup";
		return false;
	}
	if (!WriteKnob(plan->cgroup, "pids.max", kPidsMax)) {
		*why = "cannot limit the jail's processes";
		return false;
	}
	return true;
}

void
RemoveCgroup(const std::string& cgroup)
{
	for (int i = 0; i < 100; i++) {
		if (rmdir(cgroup.c_str()) == 0 || errno == ENOENT)
			return;
		usleep(10000);
	}
	Log("cgroup %s stayed", cgroup.c_str());
}

// --- the reaper: builds the root, starts the program ---

// Any failure in the reaper ends the jail before the program runs.
[[noreturn]] void
Fail(int report, const char* why)
{
	int err = errno != 0 ? errno : EIO;
	char line[256];
	int n = snprintf(line, sizeof(line), "%d %s", err, why);
	if (n > 0)
		(void)!write(report, line, static_cast<size_t>(n));
	_exit(127);
}

bool
BindDir(const std::string& source, const std::string& target, bool readonly,
	bool noexec)
{
	if (!MakeDirs(target, 0755))
		return false;
	if (mount(source.c_str(), target.c_str(), nullptr, MS_BIND | MS_REC,
			nullptr) != 0)
		return false;
	unsigned long flags = MS_BIND | MS_REMOUNT | MS_NOSUID | MS_NODEV;
	if (readonly)
		flags |= MS_RDONLY;
	if (noexec)
		flags |= MS_NOEXEC;
	return mount(nullptr, target.c_str(), nullptr, flags, nullptr) == 0;
}

bool
BindNode(const std::string& source, const std::string& target)
{
	if (!WriteText(target, "", 0644))
		return false;
	return mount(source.c_str(), target.c_str(), nullptr, MS_BIND, nullptr)
		== 0;
}

bool
MountTmpfs(const std::string& target, const char* data, unsigned long extra)
{
	if (!MakeDirs(target, 0755))
		return false;
	return mount("tmpfs", target.c_str(), "tmpfs",
		MS_NOSUID | MS_NODEV | extra, data) == 0;
}

// A directory, or the symlink it is, the same way inside the jail.
bool
BindLibrary(const std::string& root, const char* dir)
{
	struct stat st;
	if (lstat(dir, &st) != 0)
		return errno == ENOENT;
	if (S_ISLNK(st.st_mode)) {
		char link[256];
		ssize_t n = readlink(dir, link, sizeof(link) - 1);
		if (n <= 0)
			return false;
		link[n] = '\0';
		return symlink(link, (root + dir).c_str()) == 0;
	}
	return BindDir(dir, root + dir, true, false);
}

// The catalog names one program. A program under a library bind is
// already the host file. Any other program brings its host directory,
// read-only and noexec, because the registrar opens that directory by
// inode. The program file itself is a second bind and can be executed.
bool
BindProgram(const std::string& root, const std::string& binary)
{
	struct stat host;
	if (stat(binary.c_str(), &host) != 0 || !S_ISREG(host.st_mode))
		return false;
	std::string target = root + binary;
	struct stat there;
	if (stat(target.c_str(), &there) == 0) {
		return S_ISREG(there.st_mode) && there.st_ino == host.st_ino
			&& there.st_dev == host.st_dev;
	}
	size_t slash = binary.rfind('/');
	if (slash == std::string::npos || slash == 0)
		return false;
	std::string parent = binary.substr(0, slash);
	if (!BindDir(parent, root + parent, true, true))
		return false;
	if (stat(target.c_str(), &there) != 0 || !S_ISREG(there.st_mode)
		|| there.st_ino != host.st_ino || there.st_dev != host.st_dev)
		return false;
	if (mount(binary.c_str(), target.c_str(), nullptr, MS_BIND, nullptr) != 0)
		return false;
	return mount(nullptr, target.c_str(), nullptr,
		MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV, nullptr) == 0;
}

// One file of the PC, read-only.
bool
BindFile(const char* source, const std::string& target)
{
	return mount(source, target.c_str(), nullptr, MS_BIND, nullptr) == 0
		&& mount(nullptr, target.c_str(), nullptr, MS_BIND | MS_REMOUNT
			| MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, nullptr) == 0;
}

// The jail's /etc: generated, plus the read-only pieces a program needs.
bool
BuildEtc(const std::string& root, const Account& account)
{
	const std::string etc = root + "/etc";
	if (!MakeDirs(etc, 0755))
		return false;
	std::string uid = std::to_string(account.uid);
	std::string gid = std::to_string(account.gid);
	if (!WriteText(etc + "/passwd", account.name + ":x:" + uid + ":" + gid
			+ "::/root:/bin/false\n", 0644)
		|| !WriteText(etc + "/group", account.name + ":x:" + gid + ":\n", 0644)
		|| !WriteText(etc + "/hosts", "127.0.0.1\tlocalhost\n::1\tlocalhost\n",
			0644)
		|| !WriteText(etc + "/hostname", "jail\n", 0644)
		|| !WriteText(etc + "/nsswitch.conf",
			"passwd: files\ngroup: files\nhosts: files dns\n", 0644)
		|| !WriteText(etc + "/resolv.conf", "", 0644))
		return false;
	// The PC's own file, read-only and not a copy: net_server changes it in
	// place, and a program that runs for days must see the new servers.
	struct stat resolv;
	if (stat("/etc/resolv.conf", &resolv) == 0 && S_ISREG(resolv.st_mode)
		&& !BindFile("/etc/resolv.conf", etc + "/resolv.conf"))
		return false;
	// Public OS identity. The store reads VERSION_ID from it.
	std::string release;
	if (ReadText("/etc/os-release", &release) && !release.empty()
		&& !WriteText(etc + "/os-release", release, 0644))
		return false;
	for (const char* dir : {"/etc/fonts", "/etc/ssl"}) {
		struct stat st;
		if (stat(dir, &st) != 0)
			continue;
		if (!BindDir(dir, root + dir, true, true))
			return false;
	}
	return true;
}

bool
BuildDev(const std::string& root)
{
	const std::string dev = root + "/dev";
	if (!MountTmpfs(dev, "mode=755", MS_NOEXEC))
		return false;
	for (const char* node : {"/dev/null", "/dev/zero", "/dev/random",
			"/dev/urandom"}) {
		if (!BindNode(node, root + node))
			return false;
	}
	return MountTmpfs(dev + "/shm", "mode=1777", MS_NOEXEC);
}

// The card's render node and the files Mesa looks it up with (jail_gpu.h).
bool
BuildGpu(const std::string& root, const kanso::jail::Gpu& gpu)
{
	const std::string node = "/dev/dri/" + gpu.node;
	if (!MakeDirs(root + "/dev/dri", 0755) || !BindNode(node, root + node)
		|| !MountTmpfs(root + "/sys", "mode=755", MS_NOEXEC)
		|| !kanso::jail::BuildGpuSys(root, gpu)
		|| mount(nullptr, (root + "/sys").c_str(), nullptr,
			MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC,
			nullptr) != 0)
		return false;
	// Card names and per-program workarounds: public, root-owned.
	for (const char* dir : {"/usr/share/libdrm", "/usr/share/drirc.d"}) {
		struct stat st;
		if (stat(dir, &st) == 0 && !BindDir(dir, root + dir, true, true))
			return false;
	}
	return true;
}

// The allowlist root, on a fresh tmpfs. Nothing of the host is visible
// unless it is named here or in the catalog row.
bool
BuildRoot(const Plan& plan, std::string* failed)
{
	const std::string& root = plan.newroot;
	*failed = "jail tmpfs";
	if (!MountTmpfs(root, "mode=755", 0))
		return false;
	*failed = "libraries";
	// /lib64 and /usr/lib64 are the loader's search path; on Kanso they
	// are links to lib, recreated as links.
	for (const char* dir : {"/lib", "/lib64", "/usr/lib", "/usr/lib64"}) {
		if (!MakeDirs(root + "/usr", 0755) || !BindLibrary(root, dir))
			return false;
	}
	// Library packages live here. One read-only mount for every jail.
	// The dynamic linker uses the program's RUNPATH, not ld.so.conf.
	*failed = "package libraries";
	{
		struct stat libst;
		if (stat("/usr/lib/kanso/lib", &libst) == 0) {
			if (!S_ISDIR(libst.st_mode)
				|| !BindDir("/usr/lib/kanso/lib",
					root + "/usr/lib/kanso/lib", true, false))
				return false;
		}
	}
	*failed = "program";
	if (!BindProgram(root, plan.row.binary))
		return false;
	*failed = "shared data";
	// The system MIME database is public, root-owned type data. A jailed
	// app reads it to hand a link to the preferred app (https -> Iceweasel)
	// instead of Gecko's empty chooser. It holds nothing of the user's.
	// ca-certificates: /etc/ssl/certs entries are links into that tree.
	// Without it, TLS cannot find an issuer.
	// fontconfig: /etc/fonts/conf.d entries are links into that tree.
	// Without them no font answers to "sans-serif".
	for (const char* dir : {"/usr/share/fonts", "/usr/share/fontconfig",
			"/usr/share/zoneinfo",
			"/usr/share/kanso/mime_db", "/usr/share/ca-certificates",
			"/usr/share/kanso/keys"}) {
		struct stat st;
		if (stat(dir, &st) != 0)
			continue;
		if (!BindDir(dir, root + dir, true, true))
			return false;
	}
	// The App Store plans installs against the system's version. Without
	// this file it takes 2026.4 and refuses what needs a later update.
	constexpr char kBaseProvides[] = "/usr/share/kanso/base-provides";
	std::string base;
	if (plan.row.id == "depot" && ReadText(kBaseProvides, &base)
		&& !WriteText(root + kBaseProvides, base, 0444))
		return false;
	*failed = "/etc";
	if (!BuildEtc(root, plan.account))
		return false;
	*failed = "home";
	if (!BindDir(plan.home, root + "/root", false, true))
		return false;
	*failed = "tmp";
	if (!BindDir(plan.tmp, root + "/tmp", false, true))
		return false;
	*failed = "shares";
	for (const Share& share : plan.row.shares) {
		std::string target = root + share.target;
		if (share.fd < 0 || !MakeDirs(target, 0755)
			|| kanso::jail::AttachShare(share.fd, target.c_str()) != 0)
			return false;
		close(share.fd);
	}
	*failed = "/dev";
	if (!BuildDev(root))
		return false;
	*failed = "graphics card";
	if (!plan.gpu.node.empty() && !BuildGpu(root, plan.gpu))
		return false;
	*failed = "/proc";
	if (!MakeDirs(root + "/proc", 0555)
		|| mount("proc", (root + "/proc").c_str(), "proc",
			MS_NOSUID | MS_NODEV | MS_NOEXEC, nullptr) != 0)
		return false;
	// The port layer names sockets by the active account.
	*failed = "/run";
	if (!MountTmpfs(root + "/run", "mode=755", MS_NOEXEC)
		|| !MakeDirs(root + "/run/kanso", 0755)
		|| !WriteText(root + kActiveUid, std::to_string(plan.account.uid),
			0644))
		return false;
	*failed = "gate";
	if (!BindNode(plan.gate, root + kGateInJail))
		return false;
	return true;
}

// pivot_root into the jail and detach the host root.
bool
EnterRoot(const std::string& root)
{
	const std::string old = root + "/.old";
	if (mkdir(old.c_str(), 0700) != 0)
		return false;
	if (chdir(root.c_str()) != 0)
		return false;
	if (syscall(SYS_pivot_root, ".", ".old") != 0)
		return false;
	if (chdir("/") != 0)
		return false;
	if (umount2("/.old", MNT_DETACH) != 0)
		return false;
	if (rmdir("/.old") != 0)
		return false;
	// The jail root itself is read-only from here on.
	return mount(nullptr, "/", nullptr,
		MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV, nullptr) == 0;
}

// Every capability set empty, the account's ids, no_new_privs.
bool
DropToAccount(const Account& account)
{
	if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) != 0)
		return false;
	for (int cap = 0; cap <= 63; cap++) {
		if (prctl(PR_CAPBSET_DROP, cap, 0, 0, 0) != 0 && errno != EINVAL)
			return false;
	}
	if (setgroups(0, nullptr) != 0)
		return false;
	if (setresgid(account.gid, account.gid, account.gid) != 0)
		return false;
	if (setresuid(account.uid, account.uid, account.uid) != 0)
		return false;
	struct __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct data[2] = {};
	if (syscall(SYS_capset, &header, data) != 0)
		return false;
	if (syscall(SYS_capget, &header, data) != 0)
		return false;
	for (const auto& d : data) {
		if (d.effective != 0 || d.permitted != 0 || d.inheritable != 0) {
			errno = EPERM;
			return false;
		}
	}
	return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0;
}

// The development policy from JAIL-001: refuse what a jailed program
// never needs. x86-64 only; any other ABI is killed.
bool
InstallSeccomp()
{
	std::vector<sock_filter> f;
	auto stmt = [&](unsigned short code, unsigned k) {
		f.push_back(BPF_STMT(code, k));
	};
	auto jump = [&](unsigned short code, unsigned k, unsigned char jt,
		unsigned char jf) {
		f.push_back(BPF_JUMP(code, k, jt, jf));
	};
	const unsigned eperm = SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA);
	const unsigned enosys = SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA);

	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
	jump(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	jump(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1);  // x32
	stmt(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);

	const long denied[] = {
		SYS_ptrace, SYS_process_vm_readv, SYS_process_vm_writev, SYS_kcmp,
		SYS_mount, SYS_umount2, SYS_pivot_root, SYS_chroot, SYS_setns,
		SYS_unshare,
#ifdef SYS_fsopen
		SYS_fsopen, SYS_fsconfig, SYS_fsmount, SYS_fspick, SYS_move_mount,
		SYS_open_tree,
#endif
#ifdef SYS_mount_setattr
		SYS_mount_setattr,
#endif
		SYS_kexec_load, SYS_kexec_file_load, SYS_init_module,
		SYS_finit_module, SYS_delete_module, SYS_reboot, SYS_swapon,
		SYS_swapoff, SYS_acct,
		SYS_bpf, SYS_perf_event_open, SYS_userfaultfd,
		SYS_io_uring_setup, SYS_io_uring_enter, SYS_io_uring_register,
		SYS_keyctl, SYS_add_key, SYS_request_key,
		SYS_open_by_handle_at, SYS_name_to_handle_at,
	};
	for (long nr : denied) {
		jump(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(nr), 0, 1);
		stmt(BPF_RET | BPF_K, eperm);
	}
	// clone3 keeps its flags in memory seccomp cannot read.
	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone3, 0, 1);
	stmt(BPF_RET | BPF_K, enosys);
	// clone: no new namespaces (flags are argument 0).
	const unsigned nsflags = CLONE_NEWNS | CLONE_NEWUSER | CLONE_NEWPID
		| CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP;
	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_clone, 0, 4);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
	jump(BPF_JMP | BPF_JSET | BPF_K, nsflags, 0, 1);
	stmt(BPF_RET | BPF_K, eperm);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	// ioctl: no faking terminal input.
	jump(BPF_JMP | BPF_JEQ | BPF_K, SYS_ioctl, 0, 5);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1]));
	jump(BPF_JMP | BPF_JEQ | BPF_K, TIOCSTI, 2, 0);
	jump(BPF_JMP | BPF_JEQ | BPF_K, TIOCLINUX, 1, 0);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	stmt(BPF_RET | BPF_K, eperm);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);

	struct sock_fprog prog = {static_cast<unsigned short>(f.size()), f.data()};
	return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) == 0;
}

// On top of InstallSeccomp, for a jail with the graphics card.
bool
InstallGpuFilter(const kanso::jail::Gpu& gpu)
{
	std::vector<sock_filter> f = kanso::jail::GpuFilter(gpu.driver);
	if (f.empty())
		return false;
	struct sock_fprog prog = {static_cast<unsigned short>(f.size()), f.data()};
	return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) == 0;
}

std::vector<std::string>
ProgramEnv(const Plan& plan)
{
	return {
		"HOME=/root",
		"TMPDIR=/tmp",
		"XDG_RUNTIME_DIR=/tmp",
		"PATH=/usr/bin:/bin",
		"LANG=C.UTF-8",
		"USER=" + plan.account.name,
		"LOGNAME=" + plan.account.name,
		"KANSO_SESSION_USER=" + plan.account.name,
		"KANSO_SANDBOX_ID=" + plan.row.id,
		std::string("KANSO_GATE=") + kGateInJail,
	};
}

// The program: descriptors closed, privileges gone, filter on, exec.
[[noreturn]] void
RunProgram(const Plan& plan, int report)
{
	setsid();
	int null = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (null < 0 || dup2(null, 0) != 0)
		Fail(report, "stdin");
	struct rlimit files = {kMaxFiles, kMaxFiles};
	if (setrlimit(RLIMIT_NOFILE, &files) != 0)
		Fail(report, "descriptor limit");
	if (!DropToAccount(plan.account))
		Fail(report, "privileges");
	// The program's output stays in its own tmp.
	std::string log = "/tmp/" + plan.row.id + ".log";
	int out = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC
		| O_NOFOLLOW, 0600);
	if (out < 0 || dup2(out, 1) != 1 || dup2(out, 2) != 2)
		Fail(report, "output");
	// Only 0-2 and the report pipe (close-on-exec) stay open.
	if (report > 3 && syscall(SYS_close_range, 3, report - 1, 0) != 0)
		Fail(report, "descriptors");
	if (syscall(SYS_close_range, report + 1, ~0U, 0) != 0)
		Fail(report, "descriptors");
	if (chdir("/root") != 0)
		Fail(report, "chdir");
	std::vector<std::string> argStore;
	argStore.push_back(plan.row.binary);
	for (const std::string& arg : plan.args)
		argStore.push_back(arg);
	std::vector<char*> argv;
	for (std::string& arg : argStore)
		argv.push_back(arg.data());
	argv.push_back(nullptr);
	std::vector<std::string> envStore = ProgramEnv(plan);
	std::vector<char*> envp;
	for (std::string& entry : envStore)
		envp.push_back(entry.data());
	envp.push_back(nullptr);
	if (!InstallSeccomp())
		Fail(report, "seccomp");
	if (!plan.gpu.node.empty() && !InstallGpuFilter(plan.gpu))
		Fail(report, "graphics card filter");
	execve(plan.row.binary.c_str(), argv.data(), envp.data());
	Fail(report, "exec");
}

#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif

std::vector<std::string>
NoNetEnv(const Plan& plan)
{
	std::string home = "/root";
	struct passwd* pw = getpwuid(plan.account.uid);
	if (pw != nullptr && pw->pw_dir != nullptr && pw->pw_dir[0] != '\0')
		home = pw->pw_dir;
	return {
		"HOME=" + home,
		"PATH=/usr/bin:/bin",
		"LANG=C.UTF-8",
		"USER=" + plan.account.name,
		"LOGNAME=" + plan.account.name,
		"KANSO_SESSION_USER=" + plan.account.name,
	};
}

void Reply(int conn, const std::string& line);
void Refuse(int conn, int err, const std::string& why);
int Supervise(int conn, pid_t reaper);

// No file jail and no new network namespace. The seccomp filter is the
// last step before fexecve.
[[noreturn]] void
RunNoNet(const Plan& plan, int report)
{
	if (!WriteKnob(plan.cgroup, "cgroup.procs", "0"))
		Fail(report, "joining the jail cgroup");
	int prog = open(plan.row.binary.c_str(), O_RDONLY | O_CLOEXEC);
	if (prog < 0)
		Fail(report, "program");
	if (report == 3) {
		int moved = fcntl(report, F_DUPFD_CLOEXEC, 4);
		if (moved < 0)
			Fail(report, "descriptors");
		close(report);
		report = moved;
	}
	if (dup2(prog, 3) != 3)
		Fail(report, "program");
	if (prog != 3)
		close(prog);
	prog = 3;
	std::string home = "/root";
	struct passwd* pw = getpwuid(plan.account.uid);
	if (pw != nullptr && pw->pw_dir != nullptr && pw->pw_dir[0] != '\0')
		home = pw->pw_dir;
	std::vector<std::string> envStore = NoNetEnv(plan);
	if (!DropToAccount(plan.account))
		Fail(report, "privileges");
	if (report > 4 && syscall(SYS_close_range, 4, report - 1, 0) != 0)
		Fail(report, "descriptors");
	if (syscall(SYS_close_range, static_cast<unsigned>(report) + 1, ~0U, 0)
		!= 0)
		Fail(report, "descriptors");
	if (chdir(home.c_str()) != 0)
		Fail(report, "chdir");
	std::vector<std::string> argStore;
	argStore.push_back(plan.row.binary);
	for (const std::string& arg : plan.args)
		argStore.push_back(arg);
	std::vector<char*> argv;
	for (std::string& arg : argStore)
		argv.push_back(arg.data());
	argv.push_back(nullptr);
	std::vector<char*> envp;
	for (std::string& entry : envStore)
		envp.push_back(entry.data());
	envp.push_back(nullptr);
	if (!kanso_install_nonet_seccomp())
		Fail(report, "seccomp");
	syscall(SYS_execveat, prog, "", argv.data(), envp.data(), AT_EMPTY_PATH);
	Fail(report, "exec");
}

[[noreturn]] void
NoNetSupervise(int conn, Plan& plan)
{
	int report[2];
	if (pipe2(report, O_CLOEXEC) != 0) {
		Refuse(conn, errno, "pipe");
		RemoveCgroup(plan.cgroup);
		_exit(1);
	}
	pid_t child = fork();
	if (child < 0) {
		Refuse(conn, errno, "fork");
		RemoveCgroup(plan.cgroup);
		_exit(1);
	}
	if (child == 0) {
		close(report[0]);
		close(conn);
		RunNoNet(plan, report[1]);
	}
	close(report[1]);
	char status[256];
	ssize_t got = read(report[0], status, sizeof(status) - 1);
	close(report[0]);
	if (got > 0) {
		status[got] = '\0';
		Log("%s failed for %s: %s", plan.row.id.c_str(),
			plan.account.name.c_str(), status);
		Reply(conn, std::string("ERR ") + status);
		int st = 0;
		while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
		}
		RemoveCgroup(plan.cgroup);
		Reply(conn, "EXIT " + std::to_string(st));
		_exit(0);
	}
	Log("%s started for %s, pid %d", plan.row.id.c_str(),
		plan.account.name.c_str(), static_cast<int>(child));
	Reply(conn, "OK " + std::to_string(child));
	int st = Supervise(conn, child);
	RemoveCgroup(plan.cgroup);
	Reply(conn, "EXIT " + std::to_string(st));
	_exit(0);
}

pid_t gProgram = -1;

void
ForwardTerm(int)
{
	if (gProgram > 0)
		kill(gProgram, SIGTERM);
}

// PID 1 of the jail. Reports "0" to the worker once the program has
// started, or "<errno> <why>".
[[noreturn]] void
Reaper(const Plan& plan, int report)
{
	if (!WriteKnob(plan.cgroup, "cgroup.procs", "0"))
		Fail(report, "joining the jail cgroup");
	if (unshare(CLONE_NEWNS) != 0)
		Fail(report, "mount namespace");
	if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
		Fail(report, "private propagation");
	std::string failed;
	if (!BuildRoot(plan, &failed))
		Fail(report, failed.c_str());
	if (!EnterRoot(plan.newroot))
		Fail(report, "pivot_root");
	if (sethostname("jail", 4) != 0)
		Fail(report, "hostname");

	int exec[2];
	if (pipe2(exec, O_CLOEXEC) != 0)
		Fail(report, "pipe");
	pid_t child = fork();
	if (child < 0)
		Fail(report, "fork");
	if (child == 0) {
		close(exec[0]);
		RunProgram(plan, exec[1]);
	}
	close(exec[1]);
	char why[256];
	ssize_t got = read(exec[0], why, sizeof(why) - 1);
	close(exec[0]);
	if (got > 0) {
		why[got] = '\0';
		(void)!write(report, why, static_cast<size_t>(got));
		_exit(127);
	}
	gProgram = child;
	struct sigaction sa = {};
	sa.sa_handler = ForwardTerm;
	sigaction(SIGTERM, &sa, nullptr);
	if (!DropToAccount(plan.account))
		Fail(report, "reaper privileges");
	(void)!write(report, "0", 1);
	close(report);

	int status = 0;
	for (;;) {
		int st = 0;
		pid_t done = waitpid(-1, &st, 0);
		if (done < 0 && errno == EINTR)
			continue;
		if (done < 0)
			break;
		if (done == child) {
			status = st;
			break;
		}
	}
	if (WIFSIGNALED(status))
		_exit(128 + WTERMSIG(status));
	_exit(WEXITSTATUS(status));
}

void Reply(int conn, const std::string& line);

// --- the gate: the jail's one way out (JAIL-001 J2) ---

// The cgroup line a process of this jail has in /proc/<pid>/cgroup.
std::string
JailCgroupLine(const Plan& plan)
{
	return "0::" + plan.cgroup.substr(strlen("/sys/fs/cgroup"));
}

// One request per connection, from a process of this jail only:
//   WHOAMI  ->  TEAM <host pid>
void
GateServe(int conn, const Plan& plan)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);
	if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0
		|| cred.uid != plan.account.uid)
		return;
	std::string text;
	if (!ReadText("/proc/" + std::to_string(cred.pid) + "/cgroup", &text)
		|| Trim(text) != JailCgroupLine(plan))
		return;
	struct timeval tv = {2, 0};
	setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	char line[64];
	ssize_t n = read(conn, line, sizeof(line) - 1);
	if (n <= 0)
		return;
	line[n] = '\0';
	if (strcmp(line, "WHOAMI\n") == 0)
		Reply(conn, "TEAM " + std::to_string(cred.pid));
	else
		Reply(conn, "ERR");
}

// Runs in the host namespaces as the account, with no capabilities.
[[noreturn]] void
Gate(int listener, const Plan& plan)
{
	prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
	signal(SIGPIPE, SIG_IGN);
	if (!DropToAccount(plan.account)) {
		Log("gate cannot drop privileges");
		_exit(1);
	}
	for (;;) {
		int conn = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
		if (conn < 0) {
			if (errno == EINTR || errno == ECONNABORTED)
				continue;
			_exit(1);
		}
		GateServe(conn, plan);
		close(conn);
	}
}

// The gate's socket, owned by the account, and the gate process.
pid_t
StartGate(Plan* plan, std::string* why)
{
	plan->gate = plan->newroot + ".gate";
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un addr = {};
	addr.sun_family = AF_UNIX;
	if (fd < 0 || plan->gate.size() >= sizeof(addr.sun_path)) {
		*why = "gate socket";
		return -1;
	}
	memcpy(addr.sun_path, plan->gate.c_str(), plan->gate.size() + 1);
	if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0
		|| chown(plan->gate.c_str(), plan->account.uid, plan->account.gid) != 0
		|| chmod(plan->gate.c_str(), 0600) != 0 || listen(fd, 64) != 0) {
		close(fd);
		*why = "gate socket";
		return -1;
	}
	pid_t pid = fork();
	if (pid == 0)
		Gate(fd, *plan);
	close(fd);
	if (pid < 0)
		*why = "gate fork";
	return pid;
}

void
StopGate(pid_t gate, const Plan& plan)
{
	if (gate > 0) {
		kill(gate, SIGKILL);
		while (waitpid(gate, nullptr, 0) < 0 && errno == EINTR) {
		}
	}
	unlink(plan.gate.c_str());
}

// --- the worker ---

void
Reply(int conn, const std::string& line)
{
	std::string text = line + "\n";
	(void)!write(conn, text.data(), text.size());
}

void
Refuse(int conn, int err, const std::string& why)
{
	Log("refused: %s", why.c_str());
	Reply(conn, "ERR " + std::to_string(err) + " " + why);
}

// Waits for the jail, forwards TERM, kills it when the client goes away.
int
Supervise(int conn, pid_t reaper)
{
	int pidfd = static_cast<int>(syscall(SYS_pidfd_open, reaper, 0));
	if (pidfd < 0) {
		kill(reaper, SIGKILL);
		int st = 0;
		waitpid(reaper, &st, 0);
		return st;
	}
	bool open = true;
	for (;;) {
		struct pollfd fds[2] = {{pidfd, POLLIN, 0}, {conn, POLLIN, 0}};
		int n = poll(fds, open ? 2 : 1, -1);
		if (n < 0 && errno == EINTR)
			continue;
		if (fds[0].revents != 0)
			break;
		if (open && fds[1].revents != 0) {
			char buf[64];
			ssize_t got = read(conn, buf, sizeof(buf));
			if (got <= 0) {
				kill(reaper, SIGKILL);
				open = false;
			} else if (std::string(buf, static_cast<size_t>(got))
					.compare(0, 4, "TERM") == 0) {
				kill(reaper, SIGTERM);
			}
		}
	}
	close(pidfd);
	int st = 0;
	while (waitpid(reaper, &st, 0) < 0 && errno == EINTR) {
	}
	return st;
}

[[noreturn]] void
Worker(int conn)
{
	signal(SIGCHLD, SIG_DFL);
	// A client that went away must not stop the cleanup.
	signal(SIGPIPE, SIG_IGN);
	Peer peer;
	std::string why;
	if (!PeerOf(conn, &peer, &why) || !PeerAllowed(peer, &why)) {
		Refuse(conn, EACCES, why);
		_exit(1);
	}
	Account account;
	if (!AccountOf(peer.uid, &account)) {
		Refuse(conn, EACCES, "no account record");
		_exit(1);
	}
	std::string already;
	if (kanso_cli_claim(conn, account.uid, account.gid, &already))
		_exit(0);
	Request request;
	if (!ReadRequest(conn, &request, &why, already)
		|| !ArgsAllowed(request.args, &why) || !IdAllowed(request.id)) {
		Refuse(conn, EINVAL, why.empty() ? "bad catalog id" : why);
		_exit(1);
	}
	Plan plan;
	plan.args = request.args;
	plan.account = account;
	if (!FindRow(request.id, plan.account, &plan.row, &why)
		|| !ProgramTrusted(plan.row.binary, &why)
		|| (!plan.row.no_net && !PrepareTree(&plan, &why))) {
		Refuse(conn, EACCES, why);
		_exit(1);
	}
	if (!plan.row.no_net) {
		plan.newroot = std::string(kJailDirs) + "/" + std::to_string(getpid());
		if (!MakeDirs(kJailDirs, 0700) || mkdir(plan.newroot.c_str(), 0700) != 0) {
			Refuse(conn, errno, "cannot make the jail directory");
			_exit(1);
		}
	}
	if (!MakeCgroup(&plan, &why)) {
		if (!plan.row.no_net)
			rmdir(plan.newroot.c_str());
		Refuse(conn, errno, why);
		_exit(1);
	}
	if (plan.row.no_net)
		NoNetSupervise(conn, plan);
	if (kanso::jail::JailWantsGpu(plan.row.id, plan.row.binary)
		&& access(kanso::jail::kGpuOff, F_OK) != 0
		&& kanso::jail::FindGpu("/sys", &plan.gpu)) {
		// Without its node the jail starts as on a PC without a card.
		if (access(("/dev/dri/" + plan.gpu.node).c_str(), F_OK) != 0)
			plan.gpu = {};
		else
			Log("%s gets %s (%s)", plan.row.id.c_str(),
				plan.gpu.node.c_str(), plan.gpu.driver.c_str());
	}
	if (!kanso::jail::FenceLoad(&why)) {
		Log("%s not started: %s", plan.row.id.c_str(), why.c_str());
		Refuse(conn, EIO, why);
		RemoveCgroup(plan.cgroup);
		rmdir(plan.newroot.c_str());
		_exit(1);
	}
	// The gate stays in the host namespaces: fork it before unsharing.
	pid_t gate = StartGate(&plan, &why);
	if (gate < 0) {
		Refuse(conn, EIO, why);
		RemoveCgroup(plan.cgroup);
		rmdir(plan.newroot.c_str());
		unlink(plan.gate.c_str());
		_exit(1);
	}
	if (unshare(CLONE_NEWPID | CLONE_NEWIPC | CLONE_NEWUTS) != 0) {
		Refuse(conn, errno, "namespaces");
		StopGate(gate, plan);
		RemoveCgroup(plan.cgroup);
		rmdir(plan.newroot.c_str());
		_exit(1);
	}
	int report[2];
	if (pipe2(report, O_CLOEXEC) != 0) {
		Refuse(conn, errno, "pipe");
		_exit(1);
	}
	pid_t reaper = fork();
	if (reaper < 0) {
		Refuse(conn, errno, "fork");
		StopGate(gate, plan);
		RemoveCgroup(plan.cgroup);
		rmdir(plan.newroot.c_str());
		_exit(1);
	}
	if (reaper == 0) {
		close(report[0]);
		close(conn);
		Reaper(plan, report[1]);
	}
	close(report[1]);
	char status[256];
	ssize_t got = read(report[0], status, sizeof(status) - 1);
	close(report[0]);
	if (got == 1 && status[0] == '0') {
		Log("%s started for %s, pid %d", plan.row.id.c_str(),
			plan.account.name.c_str(), static_cast<int>(reaper));
		Reply(conn, "OK " + std::to_string(reaper));
	} else {
		status[got > 0 ? got : 0] = '\0';
		Log("%s failed for %s: %s", plan.row.id.c_str(),
			plan.account.name.c_str(), got > 0 ? status : "reaper died");
		Reply(conn, std::string("ERR ") + (got > 0 ? status : "5 reaper died"));
	}
	int st = Supervise(conn, reaper);
	StopGate(gate, plan);
	RemoveCgroup(plan.cgroup);
	rmdir(plan.newroot.c_str());
	Reply(conn, "EXIT " + std::to_string(st));
	_exit(0);
}

int
Listen()
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un addr = {};
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path + 1, kSocketName, sizeof(kSocketName) - 1);
	socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un,
		sun_path) + 1 + sizeof(kSocketName) - 1);
	if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0
		|| listen(fd, 16) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

}  // namespace

// VS Code's jail, where the catalog does not have it (jail_builtin.h).
// Init has written the catalog before any service starts.
static void
AddVSCodeJail()
{
	std::string text;
	std::string why;
	if (!ReadText(kCatalog, &text)
		|| !kanso::jail::CatalogWithVSCode(text, &text)
		|| !ProgramTrusted(kanso::jail::kVSCodeWindow, &why))
		return;
	// The folders Init makes for a row (Init_SandboxDirs).
	const std::string root = kanso::jail::kVSCodeRoot;
	const std::string users = root + "/users";
	for (const char* part : {"/home/.config/kanso", "/tmp", "/upper", "/work",
			"/users"}) {
		if (!MakeDirs(root + part, 0755)) {
			Log("no folders for the vscode jail: %s", strerror(errno));
			return;
		}
	}
	const std::string next = std::string(kCatalog) + ".new";
	if (chmod(users.c_str(), 01733) != 0 || !WriteText(next, text, 0644)
		|| chmod(next.c_str(), 0644) != 0
		|| rename(next.c_str(), kCatalog) != 0) {
		Log("cannot add the vscode jail: %s", strerror(errno));
		unlink(next.c_str());
		return;
	}
	Log("added the vscode jail");
}

int
main(int argc, char** argv)
{
	if (geteuid() != 0) {
		Log("must run as root");
		return 1;
	}
	// net_server asks for this when the network or its DNS servers changed.
	if (argc == 2 && strcmp(argv[1], "--fence") == 0) {
		std::string why;
		if (kanso::jail::FenceLoad(&why))
			return 0;
		Log("fence: %s", why.c_str());
		return 1;
	}
	AddVSCodeJail();
	int fd = Listen();
	if (fd < 0) {
		Log("cannot listen on @%s: %s", kSocketName, strerror(errno));
		return 1;
	}
	// Workers are reaped by the kernel; the listener never waits.
	struct sigaction sa = {};
	sa.sa_handler = SIG_IGN;
	sa.sa_flags = SA_NOCLDWAIT;
	sigaction(SIGCHLD, &sa, nullptr);
	Log("listening on @%s", kSocketName);
	for (;;) {
		int conn = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
		if (conn < 0) {
			if (errno == EINTR || errno == ECONNABORTED)
				continue;
			Log("accept: %s", strerror(errno));
			continue;
		}
		pid_t pid = fork();
		if (pid == 0) {
			close(fd);
			Worker(conn);
		}
		close(conn);
	}
}
