#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
// Host check for jaild's CLI profile. Run it as root inside a fresh
// user and mount namespace:
//
//   unshare -rm kanso-cli-jail-check /path/to/kpac-cli
//
// The program blob is a copy of /bin/sh (an ELF). execveat of a sealed
// memfd script fails on this kernel, and the store packages are ELFs.
// A sibling file named secret must not show up in the project listing.

#include "kanso-jaild-cli.h"
#include "jail_share.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace {

const char* kUuid = "11111111-2222-3333-4444-555555555555";
const char* kScript =
	"echo EXEC=$0; echo PWD=$(pwd); echo HOME=$HOME; echo TERM=$TERM; echo LINES=$LINES; "
	"echo UPD=$DISABLE_AUTOUPDATER; tty; "
	"echo LS=$(ls -A | tr '\\n' ' '); "
	"echo DOCS=$(ls \"$HOME/Documents\" 2>&1 | tr '\\n' ' '); "
	"echo STATE=$(ls -A \"$HOME/.grok\" 2>&1 | tr '\\n' ' '); "
	"echo HOMEFILES=$(ls -A \"$HOME\" 2>&1 | tr '\\n' ' '); "
	"echo SECRETHOME=$(test -e \"$HOME/secret\" && echo yes || echo no); "
	"echo RANOUT=$(./run.sh 2>&1); "
	"echo TEXIT=$(./t >/dev/null 2>&1; echo $?); "
	"echo WIN=$(stty size 2>/dev/null || echo none); "
	"echo DONE";

pid_t g_server = -1;
std::string g_sock;
std::string g_home;
std::string g_proj;

[[noreturn]] void
Die(const std::string& what)
{
	fprintf(stderr, "cli-jail-check: %s\n", what.c_str());
	if (g_server > 0)
		kill(g_server, SIGTERM);
	_exit(1);
}

void
Alarm(int)
{
	Die("timed out");
}

bool
WriteFile(const std::string& path, const std::string& body, mode_t mode)
{
	int fd = open(path.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, mode);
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
	if (fchmod(fd, mode) != 0) {
		close(fd);
		return false;
	}
	return close(fd) == 0;
}

bool
CopyFile(const std::string& from, const std::string& to, mode_t mode)
{
	int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
	if (in < 0)
		return false;
	int out = open(to.c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, mode);
	if (out < 0) {
		close(in);
		return false;
	}
	char buf[65536];
	for (;;) {
		ssize_t n = read(in, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			close(in);
			close(out);
			return false;
		}
		if (n == 0)
			break;
		size_t off = 0;
		while (off < static_cast<size_t>(n)) {
			ssize_t w = write(out, buf + off, static_cast<size_t>(n) - off);
			if (w < 0 && errno == EINTR)
				continue;
			if (w <= 0) {
				close(in);
				close(out);
				return false;
			}
			off += static_cast<size_t>(w);
		}
	}
	close(in);
	if (fchmod(out, mode) != 0) {
		close(out);
		return false;
	}
	return close(out) == 0;
}

bool
Mkdir(const std::string& path)
{
	return mkdir(path.c_str(), 0755) == 0 || errno == EEXIST;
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
OptHas(const std::string& opts, const char* name)
{
	size_t n = strlen(name);
	size_t at = 0;
	while (at < opts.size()) {
		size_t comma = opts.find(',', at);
		if (comma == std::string::npos)
			comma = opts.size();
		if (comma - at == n && opts.compare(at, n, name) == 0)
			return true;
		at = comma + 1;
	}
	return false;
}

// Field 5 is the mount point, field 6 the options. Optional fields follow
// those, then a "-" separator.
bool
MountLine(const std::string& info, const std::string& point, std::string* root,
	std::string* opts)
{
	size_t at = 0;
	while (at < info.size()) {
		size_t nl = info.find('\n', at);
		if (nl == std::string::npos)
			nl = info.size();
		std::string line = info.substr(at, nl - at);
		at = nl < info.size() ? nl + 1 : info.size();
		std::vector<std::string> field;
		size_t i = 0;
		while (i < line.size() && field.size() < 6) {
			while (i < line.size() && line[i] == ' ')
				i++;
			size_t j = i;
			while (j < line.size() && line[j] != ' ')
				j++;
			if (j > i)
				field.push_back(line.substr(i, j - i));
			i = j;
		}
		if (field.size() == 6 && field[4] == point) {
			*root = field[3];
			*opts = field[5];
			return true;
		}
	}
	return false;
}

std::string
ReadText(const std::string& path)
{
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return std::string();
	std::string out;
	char buf[4096];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		out.append(buf, static_cast<size_t>(n));
	}
	close(fd);
	return out;
}

void
CheckExecClear(const std::string& base)
{
	std::string src = base + "/noexec-src";
	std::string proj = src + "/proj";
	std::string dst = base + "/noexec-dst";
	if (!Mkdir(src) || !Mkdir(dst))
		Die("exec-clear directories");
	if (mount("tmpfs", src.c_str(), "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC,
			"mode=755") != 0)
		Die(std::string("exec-clear tmpfs: ") + strerror(errno));
	if (!Mkdir(proj) || !WriteFile(src + "/secret", "no\n", 0644)
		|| !WriteFile(proj + "/hello", "yes\n", 0644))
		Die("exec-clear files");
	int fd = kanso::jail::OpenShare(AT_FDCWD, proj.c_str(), getuid(), false,
		true);
	if (fd < 0)
		Die(std::string("exec-clear clone: ") + strerror(errno));
	if (kanso::jail::AttachShare(fd, dst.c_str()) != 0)
		Die(std::string("exec-clear attach: ") + strerror(errno));
	close(fd);
	std::string info = ReadText("/proc/self/mountinfo");
	std::string root, opts, sroot, sopts;
	if (!MountLine(info, src, &sroot, &sopts) || !OptHas(sopts, "noexec"))
		Die("host mount lost noexec");
	if (!MountLine(info, dst, &root, &opts) || OptHas(opts, "noexec"))
		Die("clone kept noexec:\n" + info);
	if (root != "/proj")
		Die("clone is not rooted at the project (" + root + ")");
	if (ReadText(dst + "/hello") != "yes\n" || !ReadText(dst + "/secret").empty())
		Die("clone shows more than the project");
	if (umount(dst.c_str()) != 0 || umount(src.c_str()) != 0)
		Die("exec-clear umount");
	fprintf(stderr, "exec-clear: clone rooted at /proj, noexec cleared, "
		"host mount still noexec\n");
}

std::string
StripCr(const std::string& text)
{
	std::string out;
	out.reserve(text.size());
	for (char c : text) {
		if (c != '\r')
			out.push_back(c);
	}
	return out;
}

int
ListenSock()
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		Die(std::string("socket: ") + strerror(errno));
	unlink(g_sock.c_str());
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (g_sock.size() >= sizeof(addr.sun_path))
		Die("socket path too long");
	memcpy(addr.sun_path, g_sock.data(), g_sock.size());
	socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path)
		+ g_sock.size() + 1);
	if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0
		|| listen(fd, 4) != 0)
		Die(std::string("listen: ") + strerror(errno));
	return fd;
}

void
Server(int fd)
{
	alarm(0);
	for (;;) {
		int conn = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
		if (conn < 0)
			_exit(0);
		std::string already;
		kanso_cli_claim(conn, getuid(), getgid(), &already);
		close(conn);
	}
}

struct Outcome {
	std::string out;
	std::string proto;
	int status = -1;
	bool ok = false;
	bool dev = false;
};

bool
SendRequest(int conn, int slave, const std::string& text)
{
	struct iovec iov;
	iov.iov_base = const_cast<char*>(text.data());
	iov.iov_len = text.size();
	char control[CMSG_SPACE(sizeof(int))];
	memset(control, 0, sizeof(control));
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(sizeof(int));
	int rights = slave;
	memcpy(CMSG_DATA(cmsg), &rights, sizeof(rights));
	ssize_t n = sendmsg(conn, &msg, MSG_NOSIGNAL);
	return n == static_cast<ssize_t>(text.size());
}

int
ConnectSock()
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path, g_sock.data(), g_sock.size());
	socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path)
		+ g_sock.size() + 1);
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

std::string
BuildRequest(const std::string& cwd, const std::vector<std::string>& args)
{
	std::string text = "CLI kanso-cli-grok\nCMD grok\n";
	if (!cwd.empty())
		text += "CWD " + cwd + "\n";
	for (const std::string& arg : args)
		text += "ARG " + arg + "\n";
	text += "ENV TERM=xterm\nENV LINES=9\nEND\n";
	return text;
}

Outcome
Launch(const std::string& cwd, const std::vector<std::string>& args,
	unsigned short rows, unsigned short cols)
{
	Outcome out;
	int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0)
		Die(std::string("pty: ") + strerror(errno));
	char name[64];
	if (ptsname_r(master, name, sizeof(name)) != 0)
		Die("ptsname");
	int slave = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (slave < 0)
		Die("slave");
	struct winsize ws = {};
	ws.ws_row = rows;
	ws.ws_col = cols;
	if (ioctl(master, TIOCSWINSZ, &ws) != 0)
		Die("winsize");
	int conn = ConnectSock();
	if (conn < 0)
		Die(std::string("connect: ") + strerror(errno));
	if (!SendRequest(conn, slave, BuildRequest(cwd, args)))
		Die("send");
	close(slave);
	char buf[1024];
	std::string pending;
	bool exited = false;
	while (!exited) {
		ssize_t n = read(conn, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		pending.append(buf, static_cast<size_t>(n));
		for (;;) {
			size_t nl = pending.find('\n');
			if (nl == std::string::npos)
				break;
			std::string line = pending.substr(0, nl);
			pending.erase(0, nl + 1);
			out.proto += line + "\n";
			if (line == "DEV")
				out.dev = true;
			else if (line.compare(0, 3, "OK ") == 0)
				out.ok = true;
			else if (line.compare(0, 5, "EXIT ") == 0) {
				out.status = atoi(line.c_str() + 5);
				exited = true;
			}
		}
	}
	close(conn);
	while (out.out.size() < 1024 * 1024) {
		ssize_t n = read(master, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		out.out.append(buf, static_cast<size_t>(n));
	}
	close(master);
	out.out = StripCr(out.out);
	return out;
}

bool
Has(const std::string& text, const char* needle)
{
	return text.find(needle) != std::string::npos;
}

void
Expect(const Outcome& out, const char* name, const std::vector<const char*>& want,
	const std::vector<const char*>& ban)
{
	if (!out.ok)
		Die(std::string(name) + " was refused\n" + out.proto + out.out);
	for (const char* needle : want) {
		if (!Has(out.out, needle))
			Die(std::string(name) + " missing [" + needle + "]\n" + out.out
				+ "\nproto:\n" + out.proto);
	}
	for (const char* needle : ban) {
		if (Has(out.out, needle))
			Die(std::string(name) + " contains [" + needle + "]\n" + out.out);
	}
	fprintf(stderr, "%s ok\n", name);
}

void
BuildTree(const std::string& base)
{
	g_home = base + "/home/root";
	g_proj = g_home + "/proj";
	std::string blobs = base + "/blobs";
	std::string launch = base + "/launch";
	std::string dev = base + "/dev";
	for (const std::string& dir : {base + "/home", g_home, g_proj,
			g_home + "/Documents", blobs, launch, dev}) {
		if (!Mkdir(dir))
			Die(std::string("mkdir ") + dir + ": " + strerror(errno));
	}
	if (!WriteFile(g_home + "/secret", "secret\n", 0644)
		|| !WriteFile(g_home + "/Documents/hello", "hello\n", 0644)
		|| !WriteFile(g_proj + "/note", "note\n", 0644)
		|| !WriteFile(g_proj + "/run.sh", "#!/bin/sh\necho RAN\n", 0755)
		|| !WriteFile(g_home + "/.grok-seed", "x\n", 0644))
		Die("tree files");
	std::string src = base + "/t.c";
	if (!WriteFile(src, "int main(void){return 7;}\n", 0644))
		Die("t.c");
	pid_t cc = fork();
	if (cc < 0)
		Die("fork gcc");
	if (cc == 0) {
		execlp("gcc", "gcc", "-O2", "-o", (g_proj + "/t").c_str(), src.c_str(),
			static_cast<char*>(nullptr));
		_exit(127);
	}
	int st = 0;
	while (waitpid(cc, &st, 0) < 0 && errno == EINTR) {
	}
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
		Die("gcc t");
	char* sh = realpath("/bin/sh", nullptr);
	if (sh == nullptr)
		Die("realpath sh");
	std::string blob = blobs + "/" + std::string(kUuid) + ".blob";
	if (!CopyFile(sh, blob, 0755))
		Die("copy sh");
	free(sh);
	std::string index =
		"package kanso-cli-grok\n"
		"exec usr/libexec/kanso-cli/kanso-cli-grok/grok\n"
		"blob " + std::string(kUuid) + "\n"
		"state .grok\n"
		"net yes\n"
		"cpu 0\n"
		"env DISABLE_AUTOUPDATER=1\n"
		"env LINES=3\n";
	if (!WriteFile(launch + "/grok", index, 0644))
		Die("index");
	if (setenv("KANSO_HOME_ROOT", (base + "/home").c_str(), 1) != 0
		|| setenv("KANSO_CLI_LAUNCH", launch.c_str(), 1) != 0
		|| setenv("KANSO_BLOB_DIR", blobs.c_str(), 1) != 0
		|| setenv("KANSO_DEV_DIR", dev.c_str(), 1) != 0)
		Die("env");
	g_home = Real(g_home);
	g_proj = Real(g_proj);
	if (g_home.empty() || g_proj.empty())
		Die("realpath tree");
}

std::string
UnownedDir()
{
	const char* cands[] = {"/root", "/var/mail", "/home/bob", nullptr};
	for (int i = 0; cands[i] != nullptr; i++) {
		struct stat st;
		if (lstat(cands[i], &st) == 0 && S_ISDIR(st.st_mode)
			&& st.st_uid != getuid())
			return cands[i];
	}
	return std::string();
}

void
RunKpac(const char* bin, const std::string& cwd, bool expect_dev)
{
	int errp[2];
	if (pipe2(errp, O_CLOEXEC) != 0)
		Die("pipe");
	int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0)
		Die("outer pty");
	char name[64];
	if (ptsname_r(master, name, sizeof(name)) != 0)
		Die("outer ptsname");
	struct winsize ws = {};
	ws.ws_row = 40;
	ws.ws_col = 120;
	if (ioctl(master, TIOCSWINSZ, &ws) != 0)
		Die("outer winsize");
	pid_t pid = fork();
	if (pid < 0)
		Die("fork kpac-cli");
	if (pid == 0) {
		alarm(0);
		close(errp[0]);
		close(master);
		int slave = open(name, O_RDWR | O_NOCTTY);
		if (slave < 0)
			_exit(127);
		if (setsid() < 0 || ioctl(slave, TIOCSCTTY, 0) != 0)
			_exit(127);
		dup2(slave, 0);
		dup2(slave, 1);
		dup2(errp[1], 2);
		if (slave > 2)
			close(slave);
		close(errp[1]);
		if (chdir(cwd.c_str()) != 0)
			_exit(127);
		setenv("TERM", "xterm", 1);
		setenv("LINES", "9", 1);
		setenv("KANSO_JAIL_SOCKET", g_sock.c_str(), 1);
		execl(bin, "grok", "-c", kScript, static_cast<char*>(nullptr));
		_exit(127);
	}
	close(errp[1]);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
	}
	std::string out, err;
	char buf[1024];
	for (;;) {
		ssize_t n = read(master, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		out.append(buf, static_cast<size_t>(n));
	}
	for (;;) {
		ssize_t n = read(errp[0], buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		err.append(buf, static_cast<size_t>(n));
	}
	close(master);
	close(errp[0]);
	out = StripCr(out);
	if (!WIFEXITED(st))
		Die(std::string("kpac-cli signal\n") + out + "\nerr:\n" + err);
	if (WEXITSTATUS(st) != 0)
		Die(std::string("kpac-cli exit ") + std::to_string(WEXITSTATUS(st))
			+ "\n" + out + "\nerr:\n" + err);
	bool dev_line = Has(err, "dev mode: grok can read and change your whole home");
	if (dev_line != expect_dev)
		Die(std::string("kpac-cli dev line\n") + err + "\n" + out);
	if (expect_dev) {
		if (!Has(out, "SECRETHOME=yes") || !Has(out, "PWD=/home/root/proj\n")
			|| !Has(out, "WIN=40 120"))
			Die(std::string("kpac-cli dev view\n") + out + "\nerr:\n" + err);
	} else if (!Has(out, "PWD=/work\n") || !Has(out, "SECRETHOME=no")
		|| !Has(out, "RAN") || !Has(out, "TEXIT=7")
		|| !Has(out, "UPD=1") || !Has(out, "LINES=3")
		|| !Has(out, "TERM=xterm") || !Has(out, "WIN=40 120")
		|| !Has(out, "DONE")) {
		Die(std::string("kpac-cli folder view\n") + out + "\nerr:\n" + err);
	}
	fprintf(stderr, "kpac-cli %s ok\n", expect_dev ? "dev" : "folder");
}

}  // namespace

int
main(int argc, char** argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: kanso-cli-jail-check <kpac-cli>\n");
		return 2;
	}
	if (getuid() != 0) {
		fprintf(stderr, "cli-jail-check: run under unshare -rm\n");
		return 2;
	}
	signal(SIGALRM, Alarm);
	alarm(60);
	char tmpl[] = "/tmp/kanso-cli-jail-XXXXXX";
	char* base = mkdtemp(tmpl);
	if (base == nullptr) {
		fprintf(stderr, "cli-jail-check: mkdtemp: %s\n", strerror(errno));
		return 1;
	}
	std::string root = Real(base);
	if (root.empty())
		Die("realpath base");
	CheckExecClear(root);
	BuildTree(root);
	g_sock = root + "/jail.sock";
	int listen_fd = ListenSock();
	g_server = fork();
	if (g_server < 0)
		Die("fork server");
	if (g_server == 0)
		Server(listen_fd);
	close(listen_fd);

	std::vector<std::string> script_args = {"-c", kScript};
	Outcome slash = Launch("/", script_args, 24, 80);
	Expect(slash, "cwd /",
		{"kpac-cli: this folder is not granted", "PWD=/\n", "EXEC=grok"},
		{"PWD=/work\n"});
	if (slash.dev)
		Die("cwd / was granted");

	Outcome home = Launch(g_home, script_args, 24, 80);
	Expect(home, "cwd home",
		{"kpac-cli: this folder is not granted", "PWD=/\n"},
		{"PWD=/work\n"});
	if (home.dev)
		Die("home itself was granted");

	std::string other = root + "/not-owned";
	if (!Mkdir(other) || lchown(other.c_str(), 1, 1) != 0) {
		other = UnownedDir();
	} else {
		struct stat ost;
		if (lstat(other.c_str(), &ost) != 0 || !S_ISDIR(ost.st_mode)
			|| ost.st_uid == getuid())
			other = UnownedDir();
	}
	if (other.empty()) {
		fprintf(stderr, "unowned folder skipped: no directory with another uid\n");
	} else {
		Outcome denied = Launch(other, script_args, 24, 80);
		Expect(denied, "unowned folder",
			{"kpac-cli: this folder is not granted", "PWD=/\n"},
			{"PWD=/work\n"});
	}

	rmdir((g_home + "/.grok").c_str());
	Outcome flags = Launch(g_proj, {"--version"}, 24, 80);
	if (!flags.ok || flags.proto.find("argument refused") != std::string::npos)
		Die(std::string("flag argument refused\n") + flags.proto + flags.out);
	fprintf(stderr, "flag --version accepted (exit %d)\n", flags.status);

	struct stat st;
	if (lstat((g_home + "/.grok").c_str(), &st) != 0 || !S_ISDIR(st.st_mode)
		|| st.st_uid != getuid() || (st.st_mode & 0777) != 0700)
		Die("state folder was not created 0700 for the account");
	if (!WriteFile(g_home + "/.grok/marker", "m\n", 0600))
		Die("state marker");

	Outcome folder = Launch(g_proj, script_args, 24, 80);
	Expect(folder, "project folder",
		{"EXEC=grok", "PWD=/work\n", "HOME=/home/root", "TERM=xterm", "LINES=3",
			"UPD=1", "RAN", "TEXIT=7", "SECRETHOME=no", "STATE=marker",
			"WIN=24 80", "DONE", "/dev/pts"},
		{"secret", "hello"});
	if (folder.dev)
		Die("dev line without a marker");
	if (Has(folder.out, "HOMEFILES=") && Has(folder.out, "secret"))
		Die("home listing shows secret");

	if (!WriteFile(root + "/dev/root", "1\n", 0600))
		Die("dev marker");
	Outcome dev = Launch(g_proj, script_args, 24, 80);
	Expect(dev, "dev mode",
		{"PWD=/home/root/proj\n", "SECRETHOME=yes", "hello", "DONE"},
		{});
	if (!dev.dev)
		Die("jaild did not send DEV");

	RunKpac(argv[1], g_proj, true);
	if (unlink((root + "/dev/root").c_str()) != 0)
		Die("remove dev marker");
	RunKpac(argv[1], g_proj, false);

	kill(g_server, SIGTERM);
	int sst = 0;
	waitpid(g_server, &sst, 0);
	fprintf(stderr, "kanso-cli-jail-check ok\n");
	return 0;
}
