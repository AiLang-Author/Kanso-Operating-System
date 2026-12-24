#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
// CLI profile for kanso-jaild. A store command is a sealed blob, started
// on the client's pty. The folder it was started in is mounted with exec.
// The rest of the home is not, unless the account's dev mode is on.

#include "kanso-jaild-cli.h"

#include "jail_nonet.h"
#include "jail_share.h"

#include <fcntl.h>
#include <grp.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <poll.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr size_t kMaxRequest = 65536;
constexpr size_t kMaxFetch = 512ull * 1024ull * 1024ull;

const char* g_step = "jail root";

struct Index {
	std::string package;
	std::string exec;
	std::string blob;
	std::string state;
	bool net = true;
	int cpu = 0;
	std::vector<std::string> env;
};

struct Request {
	std::string package;
	std::string command;
	std::string cwd;
	std::vector<std::string> args;
	std::vector<std::string> env;
	bool ended = false;
};

void
Reply(int conn, const std::string& line)
{
	std::string text = line + "\n";
	(void)!write(conn, text.data(), text.size());
}

std::string
DirOf(const char* key, const char* fallback)
{
	const char* env = getenv(key);
	std::string s = (env == nullptr || env[0] != '/') ? fallback : env;
	while (s.size() > 1 && s.back() == '/')
		s.pop_back();
	if (s.find("/../") != std::string::npos || s.find("/./") != std::string::npos)
		return fallback;
	return s;
}

bool
Recv(int conn, std::string* text, int* pty)
{
	char buf[8192];
	char control[CMSG_SPACE(sizeof(int) * 8)];
	struct iovec iov = {buf, sizeof(buf)};
	struct msghdr msg = {};
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	ssize_t n = recvmsg(conn, &msg, 0);
	if (n < 0 && errno == EINTR)
		return Recv(conn, text, pty);
	if (n <= 0)
		return false;
	text->append(buf, static_cast<size_t>(n));
	for (struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c != nullptr;
			c = CMSG_NXTHDR(&msg, c)) {
		if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
			continue;
		size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		int* fds = reinterpret_cast<int*>(CMSG_DATA(c));
		for (size_t i = 0; i < count; i++) {
			if (*pty < 0)
				*pty = fds[i];
			else
				close(fds[i]);
		}
	}
	return true;
}

bool
ReadAll(int conn, std::string* text, int* pty, std::string* why)
{
	while (text->find("\nEND\n") == std::string::npos
		&& text->compare(0, 4, "END\n") != 0) {
		if (!Recv(conn, text, pty)) {
			*why = "request ended early";
			return false;
		}
		if (text->size() > kMaxRequest) {
			*why = "request too long";
			return false;
		}
	}
	return true;
}

bool
PackageOk(const std::string& name)
{
	if (name.empty() || name.size() > 128)
		return false;
	unsigned char c0 = static_cast<unsigned char>(name[0]);
	if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z')
			|| (c0 >= '0' && c0 <= '9')))
		return false;
	for (unsigned char c : name) {
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '_'
			|| c == '+' || c == '-')
			continue;
		return false;
	}
	return true;
}

bool
CommandOk(const std::string& name)
{
	if (name.empty() || name.size() > 64 || name == "." || name == "..")
		return false;
	for (unsigned char c : name) {
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '_'
			|| c == '+' || c == '-')
			continue;
		return false;
	}
	return true;
}

bool
StateOk(const std::string& name)
{
	return CommandOk(name) && name != "." && name != "..";
}

bool
NoControls(const std::string& s)
{
	for (unsigned char c : s) {
		if (c < 0x20 || c == 0x7f)
			return false;
	}
	return true;
}

bool
ArgOk(const std::string& arg)
{
	return !arg.empty() && arg.size() <= 4096 && NoControls(arg);
}

bool
EnvNameOk(const std::string& name)
{
	if (name == "TERM" || name == "LANG" || name == "COLORTERM"
		|| name == "COLUMNS" || name == "LINES")
		return true;
	return name.size() > 3 && name.compare(0, 3, "LC_") == 0
		&& NoControls(name);
}

bool
Parse(const std::string& text, Request* req, std::string* why)
{
	bool ended = false;
	size_t at = 0;
	while (at < text.size() && !ended) {
		size_t nl = text.find('\n', at);
		if (nl == std::string::npos)
			nl = text.size();
		std::string line = text.substr(at, nl - at);
		at = nl < text.size() ? nl + 1 : text.size();
		if (line.empty())
			continue;
		if (line == "END") {
			ended = true;
		} else if (line.compare(0, 4, "CLI ") == 0 && req->package.empty()) {
			req->package = line.substr(4);
		} else if (line.compare(0, 4, "CMD ") == 0 && req->command.empty()) {
			req->command = line.substr(4);
		} else if (line.compare(0, 4, "CWD ") == 0 && req->cwd.empty()) {
			req->cwd = line.substr(4);
		} else if (line.compare(0, 4, "ARG ") == 0) {
			if (req->args.size() >= 64) {
				*why = "too many arguments";
				return false;
			}
			req->args.push_back(line.substr(4));
		} else if (line.compare(0, 4, "ENV ") == 0) {
			req->env.push_back(line.substr(4));
		} else {
			*why = "unknown request line";
			return false;
		}
	}
	req->ended = ended;
	if (!ended || !PackageOk(req->package) || !CommandOk(req->command)) {
		*why = "bad CLI request";
		return false;
	}
	for (const std::string& arg : req->args) {
		if (!ArgOk(arg)) {
			*why = "argument refused";
			return false;
		}
	}
	for (const std::string& env : req->env) {
		size_t eq = env.find('=');
		if (eq == std::string::npos || eq == 0 || !EnvNameOk(env.substr(0, eq))
			|| !NoControls(env.substr(eq + 1))) {
			*why = "environment refused";
			return false;
		}
	}
	if (!req->cwd.empty() && (req->cwd[0] != '/' || !NoControls(req->cwd))) {
		*why = "cwd refused";
		return false;
	}
	return true;
}

bool
ReadFile(const std::string& path, std::string* out)
{
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return false;
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return false;
	}
	out->clear();
	char buf[1024];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			close(fd);
			return false;
		}
		if (n == 0)
			break;
		out->append(buf, static_cast<size_t>(n));
		if (out->size() > 65536) {
			close(fd);
			return false;
		}
	}
	close(fd);
	return true;
}

bool
LoadIndex(const std::string& command, Index* index, std::string* why)
{
	std::string path = DirOf("KANSO_CLI_LAUNCH",
		"/var/lib/kanso/cli-launch/by-name") + "/" + command;
	std::string text;
	if (!ReadFile(path, &text)) {
		*why = "no command index";
		return false;
	}
	bool saw_pkg = false, saw_exec = false, saw_blob = false;
	bool saw_state = false, saw_net = false, saw_cpu = false;
	size_t at = 0;
	while (at < text.size()) {
		size_t nl = text.find('\n', at);
		if (nl == std::string::npos)
			nl = text.size();
		std::string line = text.substr(at, nl - at);
		at = nl < text.size() ? nl + 1 : text.size();
		if (line.empty())
			continue;
		size_t sp = line.find(' ');
		if (sp == std::string::npos) {
			*why = "broken command index";
			return false;
		}
		std::string key = line.substr(0, sp);
		std::string val = line.substr(sp + 1);
		if (key == "package" && !saw_pkg) {
			index->package = val;
			saw_pkg = true;
		} else if (key == "exec" && !saw_exec) {
			index->exec = val;
			saw_exec = true;
		} else if (key == "blob" && !saw_blob) {
			index->blob = val;
			saw_blob = true;
		} else if (key == "state" && !saw_state) {
			index->state = val;
			saw_state = true;
		} else if (key == "net" && !saw_net) {
			if (val != "yes" && val != "no") {
				*why = "broken command index";
				return false;
			}
			index->net = val == "yes";
			saw_net = true;
		} else if (key == "cpu" && !saw_cpu) {
			if (val != "0" && val != "2" && val != "3") {
				*why = "broken command index";
				return false;
			}
			index->cpu = val[0] - '0';
			saw_cpu = true;
		} else if (key == "env") {
			index->env.push_back(val);
		} else {
			*why = "broken command index";
			return false;
		}
	}
	if (!saw_pkg || !saw_exec || !saw_blob || !saw_state || !saw_net || !saw_cpu
		|| !PackageOk(index->package) || !StateOk(index->state)
		|| index->blob.find('/') != std::string::npos
		|| index->exec.empty() || index->exec[0] == '/'
		|| index->exec.find("..") != std::string::npos) {
		*why = "broken command index";
		return false;
	}
	return true;
}

bool
CpuFlag(const std::string& flags, const char* name)
{
	std::string needle = std::string(" ") + name + " ";
	return flags.find(needle) != std::string::npos;
}

bool
CpuOk(int level)
{
	if (level == 0)
		return true;
	if (level != 2 && level != 3)
		return false;
	std::string text;
	if (!ReadFile("/proc/cpuinfo", &text))
		return false;
	std::string flags;
	size_t at = 0;
	while (at < text.size()) {
		size_t nl = text.find('\n', at);
		if (nl == std::string::npos)
			nl = text.size();
		std::string line = text.substr(at, nl - at);
		at = nl + 1;
		if (line.compare(0, 5, "flags") != 0)
			continue;
		size_t colon = line.find(':');
		if (colon == std::string::npos)
			continue;
		flags = " " + line.substr(colon + 1) + " ";
		break;
	}
	if (flags.empty())
		return false;
	const char* v2[] = {
		"cx16", "lahf_lm", "popcnt", "sse4_1", "sse4_2", "ssse3", nullptr
	};
	for (int i = 0; v2[i] != nullptr; i++) {
		if (!CpuFlag(flags, v2[i]))
			return false;
	}
	if (!CpuFlag(flags, "pni") && !CpuFlag(flags, "sse3"))
		return false;
	if (level == 2)
		return true;
	const char* v3[] = {
		"avx", "avx2", "bmi1", "bmi2", "f16c", "fma", "abm", "movbe",
		"osxsave", nullptr
	};
	for (int i = 0; v3[i] != nullptr; i++) {
		if (!CpuFlag(flags, v3[i]))
			return false;
	}
	return true;
}

bool
WordIn(const std::string& text, const char* word)
{
	size_t n = strlen(word);
	size_t at = 0;
	while (at < text.size()) {
		while (at < text.size() && (text[at] == ' ' || text[at] == '\n'
				|| text[at] == '\t'))
			at++;
		size_t end = at;
		while (end < text.size() && text[end] != ' ' && text[end] != '\n'
			&& text[end] != '\t')
			end++;
		if (end - at == n && text.compare(at, n, word) == 0)
			return true;
		at = end;
	}
	return false;
}

bool
DevOn(const std::string& name)
{
	std::string cmd;
	if (ReadFile("/proc/cmdline", &cmd) && WordIn(cmd, "kanso.dev"))
		return true;
	std::string path = DirOf("KANSO_DEV_DIR", "/data/kanso/dev") + "/" + name;
	struct stat st;
	if (lstat(path.c_str(), &st) != 0)
		return false;
	return S_ISREG(st.st_mode) && st.st_uid == 0;
}

bool
Under(const std::string& path, const std::string& root)
{
	return path.size() > root.size()
		&& path.compare(0, root.size(), root) == 0
		&& path[root.size()] == '/';
}

std::string
Real(const std::string& path)
{
	char* got = realpath(path.c_str(), nullptr);
	if (got == nullptr)
		return std::string();
	std::string out = got;
	free(got);
	return out;
}

bool
MakeDirs(const std::string& path, mode_t mode)
{
	std::string cur;
	for (size_t i = 1; i <= path.size(); i++) {
		if (i != path.size() && path[i] != '/')
			continue;
		cur = path.substr(0, i);
		if (mkdir(cur.c_str(), mode) != 0 && errno != EEXIST)
			return false;
	}
	return true;
}

int
CopyBlob(const std::string& uuid)
{
	for (char c : uuid) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')
				|| (c >= 'A' && c <= 'F') || c == '-'))
			return -1;
	}
	std::string path = DirOf("KANSO_BLOB_DIR", "/data/blobs") + "/" + uuid
		+ ".blob";
	int in = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (in < 0)
		return -1;
	struct stat st;
	if (fstat(in, &st) != 0 || !S_ISREG(st.st_mode)
		|| st.st_size <= 0 || static_cast<uint64_t>(st.st_size) > kMaxFetch) {
		close(in);
		return -1;
	}
	int out = static_cast<int>(syscall(SYS_memfd_create, "kpac-cli",
		MFD_CLOEXEC | MFD_ALLOW_SEALING));
	if (out < 0) {
		close(in);
		return -1;
	}
	char buf[65536];
	uint64_t got = 0;
	for (;;) {
		ssize_t n = read(in, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			close(in);
			close(out);
			return -1;
		}
		if (n == 0)
			break;
		got += static_cast<uint64_t>(n);
		if (got > kMaxFetch) {
			close(in);
			close(out);
			return -1;
		}
		size_t off = 0;
		while (off < static_cast<size_t>(n)) {
			ssize_t w = write(out, buf + off, static_cast<size_t>(n) - off);
			if (w < 0 && errno == EINTR)
				continue;
			if (w <= 0) {
				close(in);
				close(out);
				return -1;
			}
			off += static_cast<size_t>(w);
		}
	}
	close(in);
	if (fchmod(out, 0755) != 0
		|| fcntl(out, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK
			| F_SEAL_SEAL) != 0) {
		close(out);
		return -1;
	}
	return out;
}

bool
BindDir(const std::string& source, const std::string& target, bool noexec)
{
	if (!MakeDirs(target, 0755))
		return false;
	if (mount(source.c_str(), target.c_str(), nullptr, MS_BIND | MS_REC,
			nullptr) != 0)
		return false;
	unsigned long flags = MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID
		| MS_NODEV;
	if (noexec)
		flags |= MS_NOEXEC;
	return mount(nullptr, target.c_str(), nullptr, flags, nullptr) == 0;
}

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
		if (!MakeDirs(root + "/usr", 0755))
			return false;
		return symlink(link, (root + dir).c_str()) == 0;
	}
	return BindDir(dir, root + dir, false);
}

bool
BindFile(const std::string& source, const std::string& target)
{
	int fd = open(target.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
	if (fd < 0)
		return false;
	close(fd);
	if (mount(source.c_str(), target.c_str(), nullptr, MS_BIND, nullptr) != 0)
		return false;
	// These are device nodes. nodev would stop them working, and a
	// read-only remount stops writes to /dev/null and /dev/urandom.
	return mount(nullptr, target.c_str(), nullptr,
		MS_BIND | MS_REMOUNT | MS_NOSUID, nullptr) == 0;
}

bool
WriteText(const std::string& path, const std::string& body)
{
	int fd = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
	if (fd < 0)
		return false;
	size_t off = 0;
	while (off < body.size()) {
		ssize_t n = write(fd, body.data() + off, body.size() - off);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			return false;
		}
		off += static_cast<size_t>(n);
	}
	return close(fd) == 0;
}

struct Built {
	int work_fd = -1;
	int state_fd = -1;
	int home_fd = -1;
	bool granted = false;
	bool dev = false;
	std::string jail_cwd;
	std::string home_in_jail;
	std::string state_name;
};

bool
PrepareGrants(const Index& index, const Request& req, uid_t uid,
	const std::string& user, Built* built, std::string* why)
{
	std::string home = DirOf("KANSO_HOME_ROOT", "/users") + "/" + user;
	built->home_in_jail = "/home/" + user;
	built->dev = DevOn(user);
	built->state_name = index.state;
	std::string cwd = req.cwd.empty() ? std::string() : Real(req.cwd);
	struct stat st;
	bool owned = !cwd.empty() && lstat(cwd.c_str(), &st) == 0
		&& S_ISDIR(st.st_mode) && st.st_uid == uid;
	bool inside = owned && Under(cwd, home);
	if (owned && cwd != "/" && cwd != home && (inside || st.st_uid == uid))
		built->granted = true;
	if (built->granted && inside)
		built->jail_cwd = built->home_in_jail + cwd.substr(home.size());
	else if (built->granted)
		built->jail_cwd = "/work";
	else
		built->jail_cwd = "/";
	std::string state = home + "/" + index.state;
	struct stat sst;
	if (lstat(state.c_str(), &sst) != 0) {
		if (mkdir(state.c_str(), 0700) != 0 && errno != EEXIST) {
			*why = "cannot make the state folder";
			return false;
		}
	} else if (!S_ISDIR(sst.st_mode)) {
		*why = "state folder is not a directory";
		return false;
	}
	if (chown(state.c_str(), uid, static_cast<gid_t>(-1)) != 0
		|| chmod(state.c_str(), 0700) != 0) {
		*why = "cannot own the state folder";
		return false;
	}
	if (built->dev) {
		built->home_fd = kanso::jail::OpenShare(AT_FDCWD, home.c_str(), uid,
			false, true);
		if (built->home_fd < 0) {
			*why = "home is not the account's folder";
			return false;
		}
	} else {
		built->state_fd = kanso::jail::OpenShare(AT_FDCWD, state.c_str(), uid,
			false, false);
		if (built->state_fd < 0) {
			*why = "state folder is not the account's";
			return false;
		}
	}
	if (built->granted && built->jail_cwd == "/work") {
		built->work_fd = kanso::jail::OpenShare(AT_FDCWD, cwd.c_str(), uid,
			false, true);
		if (built->work_fd < 0) {
			*why = "project folder is not the account's";
			return false;
		}
	} else if (built->granted && !built->dev) {
		built->work_fd = kanso::jail::OpenShare(AT_FDCWD, cwd.c_str(), uid,
			false, true);
		if (built->work_fd < 0) {
			*why = "project folder is not the account's";
			return false;
		}
		built->jail_cwd = "/work";
	}
	return true;
}

bool
ResolvPathOk(const std::string& path)
{
	if (path == "/etc/resolv.conf")
		return true;
	if (path.size() > 5 && path.compare(0, 5, "/etc/") == 0)
		return true;
	if (path.compare(0, 20, "/run/systemd/resolve/") == 0)
		return true;
	return path.compare(0, 15, "/run/resolvconf/") == 0;
}

// /etc/resolv.conf is often a symlink. Follow one that stays under /etc
// or the resolver runtime directory. Anything else leaves DNS unset.
bool
ReadResolv(std::string* out)
{
	struct stat st;
	if (lstat("/etc/resolv.conf", &st) != 0)
		return false;
	if (S_ISREG(st.st_mode))
		return ReadFile("/etc/resolv.conf", out);
	if (!S_ISLNK(st.st_mode))
		return false;
	char link[512];
	ssize_t n = readlink("/etc/resolv.conf", link, sizeof(link) - 1);
	if (n <= 0)
		return false;
	link[n] = '\0';
	std::string target = link[0] == '/' ? std::string(link)
		: std::string("/etc/") + link;
	std::string real = Real(target);
	if (real.empty() || !ResolvPathOk(real))
		return false;
	return ReadFile(real, out);
}

// The first copy of a name wins. Fixed names and the package's own lines
// are inserted before the client's, so a client cannot replace them.
void
PushEnv(std::vector<std::string>* env, const std::string& line)
{
	size_t eq = line.find('=');
	if (eq == std::string::npos || eq == 0)
		return;
	std::string name = line.substr(0, eq);
	for (const std::string& have : *env) {
		if (have.compare(0, name.size(), name) == 0 && have.size() > name.size()
			&& have[name.size()] == '=')
			return;
	}
	env->push_back(line);
}

bool
BuildRoot(const std::string& root, const Built& built, const std::string& user,
	uid_t uid, gid_t gid)
{
	g_step = "tmpfs";
	if (mount("tmpfs", root.c_str(), "tmpfs", MS_NOSUID | MS_NODEV, "mode=755")
			!= 0)
		return false;
	for (const char* dir : {"/bin", "/lib", "/lib64", "/usr/bin", "/usr/lib",
			"/usr/lib64"}) {
		g_step = dir;
		if (!BindLibrary(root, dir))
			return false;
	}
	g_step = "etc";
	if (!MakeDirs(root + "/etc", 0755))
		return false;
	std::string resolv;
	ReadResolv(&resolv);
	if (!WriteText(root + "/etc/passwd",
			user + ":x:" + std::to_string(uid) + ":" + std::to_string(gid)
			+ "::" + built.home_in_jail + ":/bin/sh\n")
		|| !WriteText(root + "/etc/group",
			user + ":x:" + std::to_string(gid) + ":\n")
		|| !WriteText(root + "/etc/resolv.conf", resolv))
		return false;
	g_step = "/etc/ssl";
	struct stat ssl;
	if (lstat("/etc/ssl", &ssl) == 0 && S_ISDIR(ssl.st_mode)
		&& !BindDir("/etc/ssl", root + "/etc/ssl", true))
		return false;
	struct stat ca;
	if (lstat("/usr/share/ca-certificates", &ca) == 0 && S_ISDIR(ca.st_mode)
		&& !BindDir("/usr/share/ca-certificates",
			root + "/usr/share/ca-certificates", true))
		return false;
	g_step = "mkdir /dev";
	if (!MakeDirs(root + "/dev", 0755))
		return false;
	for (const char* node : {"/dev/null", "/dev/zero", "/dev/urandom",
			"/dev/random"}) {
		struct stat st;
		if (lstat(node, &st) != 0)
			continue;
		g_step = node;
		if (!BindFile(node, root + node))
			return false;
	}
	// /dev/pts on the host is noexec. A user namespace cannot clear that
	// flag. Opening a pty does not execute anything from this directory.
	g_step = "/dev/pts";
	struct stat pts;
	if (lstat("/dev/pts", &pts) == 0 && S_ISDIR(pts.st_mode)
		&& !BindDir("/dev/pts", root + "/dev/pts", true))
		return false;
	g_step = "/tmp";
	if (!MakeDirs(root + "/tmp", 0755)
		|| mount("tmpfs", (root + "/tmp").c_str(), "tmpfs",
			MS_NOSUID | MS_NODEV | MS_NOEXEC, "mode=1777") != 0)
		return false;
	g_step = "/proc";
	if (!MakeDirs(root + "/proc", 0555)
		|| mount("proc", (root + "/proc").c_str(), "proc",
			MS_NOSUID | MS_NODEV | MS_NOEXEC, nullptr) != 0)
		return false;
	std::string jail_home = root + built.home_in_jail;
	if (!MakeDirs(jail_home, 0755))
		return false;
	if (built.home_fd >= 0
		&& kanso::jail::AttachShare(built.home_fd, jail_home.c_str()) != 0)
		return false;
	if (built.state_fd >= 0) {
		std::string state = jail_home + "/" + built.state_name;
		if (!MakeDirs(state, 0755)
			|| kanso::jail::AttachShare(built.state_fd, state.c_str()) != 0)
			return false;
	}
	if (built.work_fd >= 0) {
		if (!MakeDirs(root + "/work", 0755)
			|| kanso::jail::AttachShare(built.work_fd,
				(root + "/work").c_str()) != 0)
			return false;
	}
	return true;
}

bool
EnterRoot(const std::string& root)
{
	if (mkdir((root + "/.old").c_str(), 0700) != 0)
		return false;
	if (chdir(root.c_str()) != 0)
		return false;
	if (syscall(SYS_pivot_root, ".", ".old") != 0)
		return false;
	if (chdir("/") != 0)
		return false;
	if (umount2("/.old", MNT_DETACH) != 0)
		return false;
	rmdir("/.old");
	return mount(nullptr, "/", nullptr,
		MS_BIND | MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV, nullptr) == 0;
}

bool
SetgroupsDenied()
{
	std::string text;
	if (!ReadFile("/proc/self/setgroups", &text))
		return false;
	return text.compare(0, 4, "deny") == 0;
}

bool
Drop(uid_t uid, gid_t gid)
{
	// A user namespace with setgroups denied cannot clear the list. That
	// denial already stops the process from adding groups. Real root on
	// the image clears the list.
	if (setgroups(0, nullptr) != 0) {
		if (errno != EPERM || !SetgroupsDenied())
			return false;
	}
	if (setresgid(gid, gid, gid) != 0)
		return false;
	if (setresuid(uid, uid, uid) != 0)
		return false;
	return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0;
}

bool
InstallMountSeccomp()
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
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
	jump(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0);
	stmt(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	const long denied[] = {
		SYS_mount, SYS_umount2, SYS_pivot_root, SYS_chroot, SYS_setns,
		SYS_unshare, SYS_mount_setattr, SYS_move_mount, SYS_open_tree,
	};
	for (long nr : denied) {
		jump(BPF_JMP | BPF_JEQ | BPF_K, static_cast<unsigned>(nr), 0, 1);
		stmt(BPF_RET | BPF_K, eperm);
	}
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	struct sock_fprog prog = {static_cast<unsigned short>(f.size()), f.data()};
	return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &prog) == 0;
}

[[noreturn]] void
FailChild(int report, const char* why)
{
	int err = errno != 0 ? errno : EIO;
	char line[256];
	int n = snprintf(line, sizeof(line), "%d %s", err, why);
	if (n > 0)
		(void)!write(report, line, static_cast<size_t>(n));
	_exit(127);
}

struct ChildIn {
	Built built;
	Index index;
	Request request;
	int memfd;
	int pty;
	uid_t uid;
	gid_t gid;
	std::string user;
	std::string newroot;
};

[[noreturn]] void
ReapFirst(pid_t pid, int report, const ChildIn& in)
{
	close(report);
	if (in.pty >= 0)
		close(in.pty);
	if (in.memfd >= 0)
		close(in.memfd);
	if (in.built.work_fd >= 0)
		close(in.built.work_fd);
	if (in.built.state_fd >= 0)
		close(in.built.state_fd);
	if (in.built.home_fd >= 0)
		close(in.built.home_fd);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
	}
	if (WIFEXITED(st))
		_exit(WEXITSTATUS(st));
	if (WIFSIGNALED(st))
		_exit(128 + WTERMSIG(st));
	_exit(1);
}

[[noreturn]] void
Child(const ChildIn& in, int report)
{
	// /proc can be mounted in a user namespace only from a pid namespace
	// that namespace owns. The program is pid 1 there. If this parent is
	// killed, pid 1 dies with it.
	if (unshare(CLONE_NEWPID) != 0)
		FailChild(report, "pid namespace");
	pid_t pid1 = fork();
	if (pid1 < 0)
		FailChild(report, "pid namespace");
	if (pid1 > 0)
		ReapFirst(pid1, report, in);
	if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0)
		FailChild(report, "parent death");
	if (unshare(CLONE_NEWNS) != 0)
		FailChild(report, "mount namespace");
	if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
		FailChild(report, "private propagation");
	if (!BuildRoot(in.newroot, in.built, in.user, in.uid, in.gid))
		FailChild(report, g_step);
	if (!EnterRoot(in.newroot))
		FailChild(report, "pivot_root");
	if (chdir(in.built.jail_cwd.c_str()) != 0)
		FailChild(report, "chdir");
	if (setsid() < 0)
		FailChild(report, "setsid");
	if (ioctl(in.pty, TIOCSCTTY, 0) != 0)
		FailChild(report, "controlling terminal");
	if (dup2(in.pty, 0) != 0 || dup2(in.pty, 1) != 1 || dup2(in.pty, 2) != 2)
		FailChild(report, "stdio");
	if (in.pty > 2)
		close(in.pty);
	if (in.memfd != 3 && dup2(in.memfd, 3) != 3)
		FailChild(report, "program");
	if (in.memfd != 3)
		close(in.memfd);
	if (!Drop(in.uid, in.gid))
		FailChild(report, "privileges");
	if (!in.built.granted) {
		const char* msg = "kpac-cli: this folder is not granted\n";
		(void)!write(1, msg, strlen(msg));
	}
	std::vector<std::string> env;
	env.push_back("HOME=" + in.built.home_in_jail);
	env.push_back("USER=" + in.user);
	env.push_back("LOGNAME=" + in.user);
	env.push_back("TMPDIR=/tmp");
	env.push_back("PATH=/usr/bin:/bin");
	for (const std::string& line : in.index.env)
		PushEnv(&env, line);
	for (const std::string& line : in.request.env)
		PushEnv(&env, line);
	std::vector<std::string> args;
	args.push_back(in.request.command);
	for (const std::string& arg : in.request.args)
		args.push_back(arg);
	std::vector<char*> argv;
	std::vector<char*> envp;
	for (std::string& s : args)
		argv.push_back(s.data());
	argv.push_back(nullptr);
	for (std::string& s : env)
		envp.push_back(s.data());
	envp.push_back(nullptr);
	if (in.index.net) {
		if (!InstallMountSeccomp())
			FailChild(report, "seccomp");
	} else if (!kanso_install_nonet_seccomp()) {
		FailChild(report, "seccomp");
	}
	syscall(SYS_execveat, 3, "", argv.data(), envp.data(), AT_EMPTY_PATH);
	FailChild(report, "exec");
}

int
Supervise(int conn, pid_t child)
{
	int pidfd = static_cast<int>(syscall(SYS_pidfd_open, child, 0));
	if (pidfd < 0) {
		kill(child, SIGKILL);
		int st = 0;
		waitpid(child, &st, 0);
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
				kill(child, SIGKILL);
				open = false;
			}
		}
	}
	close(pidfd);
	int st = 0;
	while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
	}
	return st;
}

void
CloseBuilt(Built* built)
{
	if (built->work_fd >= 0)
		close(built->work_fd);
	if (built->state_fd >= 0)
		close(built->state_fd);
	if (built->home_fd >= 0)
		close(built->home_fd);
	built->work_fd = built->state_fd = built->home_fd = -1;
}

void
Serve(int conn, int pty, const Request& req, uid_t uid, gid_t gid,
	const std::string& user)
{
	std::string why;
	Index index;
	if (!LoadIndex(req.command, &index, &why) || index.package != req.package) {
		Reply(conn, "ERR 22 " + (why.empty() ? std::string("package mismatch")
			: why));
		close(pty);
		return;
	}
	if (!CpuOk(index.cpu)) {
		Reply(conn, "ERR 22 this CPU cannot run " + index.package);
		close(pty);
		return;
	}
	Built built;
	if (!PrepareGrants(index, req, uid, user, &built, &why)) {
		Reply(conn, "ERR 13 " + why);
		CloseBuilt(&built);
		close(pty);
		return;
	}
	int memfd = CopyBlob(index.blob);
	if (memfd < 0) {
		Reply(conn, "ERR 5 program blob");
		CloseBuilt(&built);
		close(pty);
		return;
	}
	std::string newroot = "/tmp/kanso-cli-jail-" + std::to_string(getpid());
	if (mkdir(newroot.c_str(), 0700) != 0) {
		Reply(conn, "ERR 5 jail directory");
		close(memfd);
		CloseBuilt(&built);
		close(pty);
		return;
	}
	int report[2];
	if (pipe2(report, O_CLOEXEC) != 0) {
		Reply(conn, "ERR 5 pipe");
		rmdir(newroot.c_str());
		close(memfd);
		CloseBuilt(&built);
		close(pty);
		return;
	}
	ChildIn in;
	in.built = built;
	in.index = index;
	in.request = req;
	in.memfd = memfd;
	in.pty = pty;
	in.uid = uid;
	in.gid = gid;
	in.user = user;
	in.newroot = newroot;
	pid_t child = fork();
	if (child < 0) {
		Reply(conn, "ERR 5 fork");
		close(report[0]);
		close(report[1]);
		rmdir(newroot.c_str());
		close(memfd);
		CloseBuilt(&built);
		close(pty);
		return;
	}
	if (child == 0) {
		close(report[0]);
		close(conn);
		Child(in, report[1]);
	}
	close(report[1]);
	close(memfd);
	close(pty);
	CloseBuilt(&built);
	char status[256];
	ssize_t got = read(report[0], status, sizeof(status) - 1);
	close(report[0]);
	if (got > 0) {
		status[got] = '\0';
		Reply(conn, std::string("ERR ") + status);
		int st = 0;
		while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
		}
		rmdir(newroot.c_str());
		Reply(conn, "EXIT " + std::to_string(st));
		return;
	}
	if (built.dev)
		Reply(conn, "DEV");
	Reply(conn, "OK " + std::to_string(child));
	int st = Supervise(conn, child);
	rmdir(newroot.c_str());
	Reply(conn, "EXIT " + std::to_string(st));
}

}  // namespace

bool
kanso_cli_claim(int conn, uid_t uid, gid_t gid, std::string* already)
{
	std::string text;
	int pty = -1;
	if (!Recv(conn, &text, &pty)) {
		if (already != nullptr)
			*already = text;
		return false;
	}
	size_t nl = text.find('\n');
	std::string first = nl == std::string::npos ? text : text.substr(0, nl);
	if (first.compare(0, 4, "CLI ") != 0) {
		if (already != nullptr)
			*already = text;
		if (pty >= 0)
			close(pty);
		return false;
	}
	std::string why;
	if (!ReadAll(conn, &text, &pty, &why)) {
		Reply(conn, "ERR 22 " + why);
		if (pty >= 0)
			close(pty);
		return true;
	}
	Request req;
	if (!Parse(text, &req, &why)) {
		Reply(conn, "ERR 22 " + why);
		if (pty >= 0)
			close(pty);
		return true;
	}
	if (pty < 0) {
		Reply(conn, "ERR 22 no terminal");
		return true;
	}
	struct passwd* pw = getpwuid(uid);
	if (pw == nullptr || pw->pw_name == nullptr || !CommandOk(pw->pw_name)) {
		Reply(conn, "ERR 13 no account record");
		close(pty);
		return true;
	}
	Serve(conn, pty, req, uid, gid, pw->pw_name);
	return true;
}
