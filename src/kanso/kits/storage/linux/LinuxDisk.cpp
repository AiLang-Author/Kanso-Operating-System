#include "LinuxDisk.h"
#include "VolumeMount.h"

#include <linux/cdrom.h>
#include <linux/loop.h>

#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <sys/syscall.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <mutex>

namespace kanso {
namespace disk {
namespace {

constexpr int64_t kMiB = 1024 * 1024;
constexpr int64_t kMinGap = 8 * kMiB;

std::mutex gLock;
std::string gFailure;
std::vector<std::string> gFiles;
int32_t gNextId = 1;
std::vector<std::pair<std::string, int32_t>> gIds;

struct LiveMount {
	std::string path;
	int64_t offset = 0;
	std::string point;
	std::string loop;
	bool created = false;
};
std::vector<LiveMount> gLive;
// Paths whose ntfs3 or exfat mount fell back to read-only. Cleared when
// DriveSetup reads one.
std::vector<std::string> gDirtyPaths;

// Flat dirent.h puts d_name at a different offset than glibc readdir().
// Read directory names with the Linux record so a kit build still sees
// /sys/class/block.
struct LinuxDirent64 {
	uint64_t ino;
	int64_t off;
	unsigned short reclen;
	unsigned char type;
	char name[256];
};

static_assert(offsetof(LinuxDirent64, name) == 19, "linux_dirent64 name");

std::vector<std::string>
DirNames(const char* path)
{
	std::vector<std::string> names;
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return names;
	alignas(LinuxDirent64) char buf[8192];
	for (;;) {
		long n = syscall(SYS_getdents64, fd, buf, sizeof(buf));
		if (n <= 0)
			break;
		for (long pos = 0; pos < n;) {
			auto* ent = reinterpret_cast<LinuxDirent64*>(buf + pos);
			if (ent->reclen == 0)
				break;
			if (ent->name[0] != '\0' && ent->name[0] != '.')
				names.emplace_back(ent->name);
			pos += ent->reclen;
		}
	}
	close(fd);
	return names;
}

std::string
ReadFile(const std::string& path)
{
	FILE* file = fopen(path.c_str(), "r");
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
FirstLine(const std::string& text)
{
	size_t end = text.find('\n');
	std::string line = text.substr(0, end);
	while (!line.empty() && (line.back() == '\r' || line.back() == ' '
			|| line.back() == '\t'))
		line.pop_back();
	size_t start = 0;
	while (start < line.size() && (line[start] == ' ' || line[start] == '\t'))
		start++;
	return line.substr(start);
}

std::string
Unescape(const std::string& in)
{
	std::string out;
	out.reserve(in.size());
	for (size_t i = 0; i < in.size(); i++) {
		if (in[i] == '\\' && i + 3 < in.size()
			&& in[i + 1] >= '0' && in[i + 1] <= '7'
			&& in[i + 2] >= '0' && in[i + 2] <= '7'
			&& in[i + 3] >= '0' && in[i + 3] <= '7') {
			int value = (in[i + 1] - '0') * 64 + (in[i + 2] - '0') * 8
				+ (in[i + 3] - '0');
			out.push_back(static_cast<char>(value));
			i += 3;
		} else
			out.push_back(in[i]);
	}
	return out;
}

std::vector<std::string>
Split(const std::string& text, char sep)
{
	std::vector<std::string> out;
	size_t at = 0;
	while (at <= text.size()) {
		size_t end = text.find(sep, at);
		if (end == std::string::npos)
			end = text.size();
		out.push_back(text.substr(at, end - at));
		if (end == text.size())
			break;
		at = end + 1;
	}
	return out;
}

std::vector<std::string>
Words(const std::string& text)
{
	std::vector<std::string> out;
	size_t at = 0;
	while (at < text.size()) {
		while (at < text.size() && text[at] == ' ')
			at++;
		if (at >= text.size())
			break;
		size_t end = text.find(' ', at);
		if (end == std::string::npos)
			end = text.size();
		out.push_back(text.substr(at, end - at));
		at = end;
	}
	return out;
}

std::string
BaseName(const std::string& path)
{
	size_t slash = path.rfind('/');
	if (slash == std::string::npos)
		return path;
	return path.substr(slash + 1);
}

std::string
Canonical(const std::string& path)
{
	char buf[4096];
	if (realpath(path.c_str(), buf) == nullptr)
		return path;
	return std::string(buf);
}

bool
Skipped(const std::string& name)
{
	static const char* prefixes[] = {
		"loop", "ram", "dm-", "zram", "nbd", "fd", nullptr
	};
	for (int i = 0; prefixes[i] != nullptr; i++) {
		size_t n = strlen(prefixes[i]);
		if (name.compare(0, n, prefixes[i]) == 0)
			return true;
	}
	return false;
}

std::string
Tool(const char* name)
{
	static const char* dirs[] = {
		"/usr/sbin/", "/sbin/", "/usr/bin/", "/bin/", nullptr
	};
	for (int i = 0; dirs[i] != nullptr; i++) {
		std::string path = std::string(dirs[i]) + name;
		if (access(path.c_str(), X_OK) == 0)
			return path;
	}
	return std::string();
}

bool
Readable(const std::string& path)
{
	return access(path.c_str(), R_OK) == 0;
}

int64_t
AlignUp(int64_t value)
{
	return (value + kMiB - 1) & ~(kMiB - 1);
}

int64_t
AlignDown(int64_t value)
{
	if (value < 0)
		return 0;
	return value & ~(kMiB - 1);
}

int64_t
ParseBytes(const std::string& text)
{
	return static_cast<int64_t>(strtoll(text.c_str(), nullptr, 10));
}

std::string
Sanitize(const std::string& in)
{
	std::string out;
	for (unsigned char c : in) {
		if (c < 32 || c == '/' || c == '\\' || c == '"' || c == ':')
			continue;
		out.push_back(static_cast<char>(c));
	}
	size_t begin = 0;
	while (begin < out.size() && (out[begin] == ' ' || out[begin] == '.'))
		begin++;
	size_t end = out.size();
	while (end > begin && (out[end - 1] == ' ' || out[end - 1] == '.'))
		end--;
	return out.substr(begin, end - begin);
}

std::string
Clip(const std::string& in, size_t maxLen)
{
	std::string clean = Sanitize(in);
	if (clean.size() > maxLen)
		clean.resize(maxLen);
	return clean;
}

struct MountRow {
	std::string point;
	std::string source;
	std::string fs;
	unsigned major = 0;
	unsigned minor = 0;
};

std::string NodeForRdev(unsigned major, unsigned minor);

std::vector<MountRow>
ReadMounts()
{
	std::vector<MountRow> rows;
	std::string text = ReadFile("/proc/self/mountinfo");
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(at, end - at);
		at = end + 1;
		size_t sep = line.find(" - ");
		if (sep == std::string::npos)
			continue;
		std::vector<std::string> left = Words(line.substr(0, sep));
		std::vector<std::string> right = Words(line.substr(sep + 3));
		if (left.size() < 5 || right.size() < 2)
			continue;
		MountRow row;
		row.point = Unescape(left[4]);
		row.fs = right[0];
		row.source = Unescape(right[1]);
		unsigned maj = 0;
		unsigned min = 0;
		if (sscanf(left[2].c_str(), "%u:%u", &maj, &min) == 2) {
			row.major = maj;
			row.minor = min;
		}
		bool blockSource = row.point == "/" || row.source == "/dev/root"
			|| row.source.compare(0, 5, "/dev/") == 0;
		if (blockSource && (row.source.empty() || row.source == "/dev/root"
				|| access(row.source.c_str(), F_OK) != 0)) {
			std::string mapped = NodeForRdev(row.major, row.minor);
			if (!mapped.empty())
				row.source = mapped;
		}
		rows.push_back(row);
	}
	return rows;
}

std::string
NodeForRdev(unsigned major, unsigned minor)
{
	for (const std::string& name : DirNames("/sys/class/block")) {
		std::string dev = FirstLine(ReadFile(
			"/sys/class/block/" + name + "/dev"));
		unsigned maj = 0;
		unsigned min = 0;
		if (sscanf(dev.c_str(), "%u:%u", &maj, &min) == 2
			&& maj == major && min == minor)
			return "/dev/" + name;
	}
	return std::string();
}

std::string
DiskName(const std::string& devPath)
{
	if (devPath.compare(0, 5, "/dev/") != 0)
		return std::string();
	std::string name = BaseName(devPath);
	std::string part = "/sys/class/block/" + name + "/partition";
	if (access(part.c_str(), F_OK) != 0)
		return name;
	char buf[4096];
	std::string link = "/sys/class/block/" + name;
	if (realpath(link.c_str(), buf) == nullptr)
		return name;
	std::string full(buf);
	size_t slash = full.rfind('/');
	if (slash == std::string::npos || slash == 0)
		return name;
	std::string parent = full.substr(0, slash);
	size_t slash2 = parent.rfind('/');
	if (slash2 == std::string::npos)
		return name;
	return parent.substr(slash2 + 1);
}

bool
KernelLists(const std::string& type)
{
	if (type.empty())
		return false;
	std::string text = ReadFile("/proc/filesystems");
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string line = FirstLine(text.substr(at, end - at));
		at = end + 1;
		if (line.compare(0, 5, "nodev") == 0)
			continue;
		if (line == type)
			return true;
	}
	return false;
}

std::string
MountType(const std::string& probed)
{
	if (KernelLists(probed))
		return probed;
	if (probed == "ntfs" && KernelLists("ntfs3"))
		return "ntfs3";
	return std::string();
}

bool
DeniedFs(const std::string& type)
{
	return type.empty() || type == "swap" || type == "crypto_LUKS"
		|| type == "LVM2_member" || type == "linux_raid_member";
}

struct ToolResult {
	int status = 0;
	std::string out;
	std::string err;
};

void
Remember(const std::string& text)
{
	std::lock_guard<std::mutex> guard(gLock);
	gFailure = text;
}

void
NoteTool(const std::vector<std::string>& args, const ToolResult& result)
{
	if (result.status == 0)
		return;
	std::string line = FirstLine(result.err);
	if (line.empty())
		line = FirstLine(result.out);
	std::string base = args.empty() ? std::string() : BaseName(args[0]);
	std::string text;
	if (base.compare(0, 4, "mkfs") == 0 || base == "mke2fs")
		text = "Formatting did not finish.";
	else if (base == "parted")
		text = "The disk change did not finish.";
	else
		text = "The disk tool did not finish.";
	if (!line.empty())
		text += " " + line;
	else
		text += " The tool did not say why.";
	Remember(text);
}

bool
TouchesDevice(const std::vector<std::string>& args)
{
	for (const std::string& arg : args) {
		if (arg.compare(0, 5, "/dev/") == 0)
			return true;
	}
	return false;
}

// The desktop session is not root. /usr/sbin/kanso-disk listens on this
// abstract socket and runs parted and mkfs. One request, two reply lines:
// a status number, then the sentence to show.
bool
DiskHelper(const std::vector<std::string>& lines, int* status, std::string* message)
{
	*status = EIO;
	message->clear();
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	sockaddr_un address;
	std::memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	static const char kName[] = "kanso/disk";
	std::memcpy(address.sun_path + 1, kName, sizeof(kName) - 1);
	socklen_t length = static_cast<socklen_t>(
		offsetof(sockaddr_un, sun_path) + sizeof(kName));
	if (connect(fd, reinterpret_cast<sockaddr*>(&address), length) != 0) {
		close(fd);
		return false;
	}
	std::string request;
	for (const std::string& line : lines) {
		request += line;
		request += '\n';
	}
	size_t left = 0;
	while (left < request.size()) {
		ssize_t wrote = write(fd, request.data() + left, request.size() - left);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return false;
		}
		left += static_cast<size_t>(wrote);
	}
	shutdown(fd, SHUT_WR);
	std::string reply;
	char buf[512];
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		if (reply.size() < 8192)
			reply.append(buf, static_cast<size_t>(n));
	}
	close(fd);
	size_t nl = reply.find('\n');
	if (nl == std::string::npos)
		return false;
	*status = std::atoi(reply.c_str());
	size_t start = nl + 1;
	size_t end = reply.find('\n', start);
	*message = reply.substr(start, end == std::string::npos
		? std::string::npos : end - start);
	return true;
}

ToolResult
Run(const std::vector<std::string>& args, const char* input = nullptr)
{
	ToolResult result;
	if (args.empty() || args[0].empty()) {
		result.status = ENOENT;
		Remember("A disk tool is missing.");
		return result;
	}
	if (geteuid() != 0 && TouchesDevice(args)) {
		std::vector<std::string> lines;
		lines.push_back("EXEC " + std::to_string(args.size()));
		for (const std::string& arg : args)
			lines.push_back(arg);
		if (input != nullptr && input[0] != '\0')
			lines.push_back(std::string("IN ") + FirstLine(input));
		else
			lines.push_back("IN -");
		std::string text;
		if (!DiskHelper(lines, &result.status, &text)) {
			result.status = EPERM;
			text = "This disk could not be changed. The disk helper is not running.";
		}
		if (result.status != 0)
			Remember(text);
		else
			Remember("");
		return result;
	}
	int outPipe[2] = {-1, -1};
	int errPipe[2] = {-1, -1};
	int inPipe[2] = {-1, -1};
	if (pipe(outPipe) != 0 || pipe(errPipe) != 0
		|| (input != nullptr && pipe(inPipe) != 0)) {
		result.status = errno == 0 ? EIO : errno;
		if (outPipe[0] >= 0)
			close(outPipe[0]);
		if (outPipe[1] >= 0)
			close(outPipe[1]);
		if (errPipe[0] >= 0)
			close(errPipe[0]);
		if (errPipe[1] >= 0)
			close(errPipe[1]);
		if (inPipe[0] >= 0)
			close(inPipe[0]);
		if (inPipe[1] >= 0)
			close(inPipe[1]);
		return result;
	}
	pid_t pid = fork();
	if (pid < 0) {
		result.status = errno;
		close(outPipe[0]);
		close(outPipe[1]);
		close(errPipe[0]);
		close(errPipe[1]);
		if (inPipe[0] >= 0)
			close(inPipe[0]);
		if (inPipe[1] >= 0)
			close(inPipe[1]);
		return result;
	}
	if (pid == 0) {
		if (input != nullptr) {
			dup2(inPipe[0], STDIN_FILENO);
			close(inPipe[0]);
			close(inPipe[1]);
		} else {
			int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
			if (devnull >= 0) {
				dup2(devnull, STDIN_FILENO);
				close(devnull);
			}
		}
		dup2(outPipe[1], STDOUT_FILENO);
		dup2(errPipe[1], STDERR_FILENO);
		close(outPipe[0]);
		close(outPipe[1]);
		close(errPipe[0]);
		close(errPipe[1]);
		std::vector<char*> argv;
		argv.reserve(args.size() + 1);
		for (const std::string& arg : args)
			argv.push_back(const_cast<char*>(arg.c_str()));
		argv.push_back(nullptr);
		execv(argv[0], argv.data());
		_exit(127);
	}
	close(outPipe[1]);
	close(errPipe[1]);
	if (input != nullptr) {
		close(inPipe[0]);
		size_t left = strlen(input);
		const char* cursor = input;
		while (left > 0) {
			ssize_t wrote = write(inPipe[1], cursor, left);
			if (wrote < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			cursor += wrote;
			left -= static_cast<size_t>(wrote);
		}
		close(inPipe[1]);
	}
	pollfd fds[2];
	fds[0].fd = outPipe[0];
	fds[0].events = POLLIN;
	fds[1].fd = errPipe[0];
	fds[1].events = POLLIN;
	int openPipes = 2;
	while (openPipes > 0) {
		if (poll(fds, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		for (int i = 0; i < 2; i++) {
			if (fds[i].fd < 0)
				continue;
			if ((fds[i].revents & (POLLIN | POLLHUP | POLLERR)) == 0)
				continue;
			char buf[4096];
			ssize_t n = read(fds[i].fd, buf, sizeof(buf));
			if (n > 0) {
				std::string& dest = i == 0 ? result.out : result.err;
				if (dest.size() < 256 * 1024)
					dest.append(buf, static_cast<size_t>(n));
			} else {
				close(fds[i].fd);
				fds[i].fd = -1;
				fds[i].events = 0;
				openPipes--;
			}
		}
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (WIFEXITED(status))
		result.status = WEXITSTATUS(status) == 0 ? 0 : EIO;
	else
		result.status = EIO;
	if (result.status != 0)
		NoteTool(args, result);
	else
		Remember("");
	return result;
}

void
Report(const char* what, const ToolResult& result)
{
	if (result.status == 0)
		return;
	std::string line = FirstLine(result.err);
	if (line.empty())
		line = FirstLine(result.out);
	if (!line.empty())
		fprintf(stderr, "disk: %s: %s\n", what, line.c_str());
}

void
TakeProbeField(const std::string& text, int index, std::string* out)
{
	if (out == nullptr)
		return;
	out->clear();
	size_t at = 0;
	for (int i = 0; i < index; i++) {
		size_t tab = text.find('\t', at);
		if (tab == std::string::npos)
			return;
		at = tab + 1;
	}
	size_t tab = text.find('\t', at);
	*out = text.substr(at, tab == std::string::npos ? std::string::npos : tab - at);
}

bool
Probe(const std::string& path, int64_t offset, std::string* type, std::string* label,
	std::string* partLabel, std::string* ptType)
{
	type->clear();
	label->clear();
	if (partLabel != nullptr)
		partLabel->clear();
	if (ptType != nullptr)
		ptType->clear();
	if (path.compare(0, 5, "/dev/") == 0 && geteuid() != 0) {
		std::vector<std::string> lines;
		lines.push_back("PROBE\t" + path);
		int status = 0;
		std::string text;
		if (!DiskHelper(lines, &status, &text) || status != 0)
			return false;
		TakeProbeField(text, 0, type);
		TakeProbeField(text, 1, label);
		TakeProbeField(text, 2, partLabel);
		TakeProbeField(text, 3, ptType);
		return !type->empty() || (ptType != nullptr && !ptType->empty());
	}
	if (!Readable(path))
		return false;
	std::string blkid = Tool("blkid");
	if (blkid.empty())
		return false;
	std::vector<std::string> args = {blkid, "-p", "-o", "export"};
	if (offset > 0) {
		args.push_back("-O");
		args.push_back(std::to_string(offset));
	}
	args.push_back(path);
	ToolResult result = Run(args);
	if (result.status != 0 && result.out.empty())
		return false;
	size_t at = 0;
	while (at < result.out.size()) {
		size_t end = result.out.find('\n', at);
		if (end == std::string::npos)
			end = result.out.size();
		std::string line = result.out.substr(at, end - at);
		at = end + 1;
		if (line.compare(0, 5, "TYPE=") == 0)
			*type = line.substr(5);
		else if (line.compare(0, 6, "LABEL=") == 0)
			*label = line.substr(6);
		else if (partLabel != nullptr && partLabel->empty()
			&& (line.compare(0, 10, "PARTLABEL=") == 0
				|| line.compare(0, 16, "PART_ENTRY_NAME=") == 0))
			*partLabel = line.substr(line.compare(0, 10, "PARTLABEL=") == 0 ? 10 : 16);
		else if (ptType != nullptr && ptType->empty()
			&& (line.compare(0, 7, "PTTYPE=") == 0
				|| line.compare(0, 18, "PART_ENTRY_SCHEME=") == 0))
			*ptType = line.substr(line.compare(0, 7, "PTTYPE=") == 0 ? 7 : 18);
	}
	return !type->empty() || (ptType != nullptr && !ptType->empty());
}

std::vector<std::string>
ListBlock()
{
	std::vector<std::string> names = DirNames("/sys/class/block");
	std::sort(names.begin(), names.end());
	return names;
}

void
ReadSysfsNode(const std::string& name, BlockNode* node)
{
	std::string base = "/sys/class/block/" + name;
	node->name = name;
	node->path = "/dev/" + name;
	std::string size = FirstLine(ReadFile(base + "/size"));
	if (!size.empty())
		node->size = ParseBytes(size) * 512;
	std::string start = FirstLine(ReadFile(base + "/start"));
	if (!start.empty())
		node->offset = ParseBytes(start) * 512;
	node->readOnly = FirstLine(ReadFile(base + "/ro")) == "1";
	node->removable = FirstLine(ReadFile(base + "/removable")) == "1";
	std::string logical = FirstLine(ReadFile(base + "/queue/logical_block_size"));
	if (logical.empty())
		logical = FirstLine(ReadFile(base + "/queue/hw_sector_size"));
	if (!logical.empty())
		node->blockSize = static_cast<uint32_t>(ParseBytes(logical));
	if (node->blockSize == 0)
		node->blockSize = 512;
	std::string part = FirstLine(ReadFile(base + "/partition"));
	if (!part.empty())
		node->partNumber = static_cast<int>(ParseBytes(part));
	std::string scsi = FirstLine(ReadFile(base + "/device/type"));
	node->optical = scsi == "5" || name.compare(0, 2, "sr") == 0;
	if (node->optical)
		node->readOnly = true;
	node->model = FirstLine(ReadFile(base + "/device/model"));
	node->hasMedia = node->size > 0 || node->optical;
	node->isDevice = node->partNumber == 0;
}

std::string
LoopBacking(const std::string& source)
{
	if (BaseName(source).compare(0, 4, "loop") != 0)
		return std::string();
	return FirstLine(ReadFile("/sys/class/block/" + BaseName(source)
		+ "/loop/backing_file"));
}

int64_t
LoopOffset(const std::string& source)
{
	std::string text = FirstLine(ReadFile("/sys/class/block/" + BaseName(source)
		+ "/loop/offset"));
	if (text.empty())
		return 0;
	return ParseBytes(text);
}

void
ApplyMount(BlockNode* node, const std::vector<MountRow>& mounts)
{
	for (const MountRow& row : mounts) {
		bool hit = row.source == node->path || Canonical(row.source) == node->path;
		if (!hit && node->isFile) {
			std::string backing = LoopBacking(row.source);
			hit = !backing.empty() && Canonical(backing) == node->path
				&& LoopOffset(row.source) == node->offset;
		}
		if (!hit)
			continue;
		node->mounted = true;
		node->mountPoint = row.point;
		if (node->fsLinux.empty())
			node->fsLinux = row.fs;
		if (row.fs == "iso9660" || row.fs == "udf")
			node->readOnly = true;
		return;
	}
}

void
ApplyProbe(BlockNode* node)
{
	if (node->path.compare(0, 5, "/dev/") != 0 && !Readable(node->path))
		return;
	int64_t offset = node->isFile ? node->offset : 0;
	std::string type;
	std::string label;
	std::string partLabel;
	std::string ptType;
	if (!Probe(node->path, offset, &type, &label, &partLabel, &ptType))
		return;
	if (node->fsLinux.empty() || node->fsLinux == "swap")
		node->fsLinux = type;
	if (node->label.empty())
		node->label = label;
	if (node->partName.empty())
		node->partName = partLabel;
	if (node->partNumber == 0 && node->tableKind.empty()
		&& (ptType == "gpt" || ptType == "msdos"))
		node->tableKind = ptType;
}

std::vector<std::string>
TakenPoints(const std::vector<MountRow>& mounts, const std::string& home)
{
	std::vector<std::string> taken;
	for (const MountRow& row : mounts)
		taken.push_back(row.point);
	if (home.empty())
		return taken;
	for (const std::string& name : DirNames(home.c_str()))
		taken.push_back(home + "/" + name);
	return taken;
}

int
AttachLoop(const BlockNode& node, std::string* loopPath)
{
	int control = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
	if (control < 0)
		return errno;
	int number = ioctl(control, LOOP_CTL_GET_FREE);
	int error = errno;
	close(control);
	if (number < 0)
		return error == 0 ? ENODEV : error;
	std::string path = "/dev/loop" + std::to_string(number);
	int loopFd = open(path.c_str(), O_RDWR | O_CLOEXEC);
	if (loopFd < 0)
		return errno;
	int fileFd = open(node.path.c_str(), (node.readOnly ? O_RDONLY : O_RDWR) | O_CLOEXEC);
	if (fileFd < 0) {
		error = errno;
		close(loopFd);
		return error;
	}
	loop_config config;
	memset(&config, 0, sizeof(config));
	config.fd = static_cast<__u32>(fileFd);
	config.info.lo_offset = static_cast<__u64>(node.offset);
	config.info.lo_sizelimit = static_cast<__u64>(node.size);
	config.info.lo_flags = LO_FLAGS_AUTOCLEAR;
	if (ioctl(loopFd, LOOP_CONFIGURE, &config) != 0) {
		error = errno;
		close(fileFd);
		close(loopFd);
		return error == 0 ? EIO : error;
	}
	close(fileFd);
	close(loopFd);
	*loopPath = path;
	return 0;
}

void
DetachLoop(const std::string& loopPath)
{
	if (loopPath.empty())
		return;
	int fd = open(loopPath.c_str(), O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return;
	ioctl(fd, LOOP_CLR_FD, 0);
	close(fd);
}

bool
ParseParted(const std::string& text, BlockNode* disk)
{
	bool saw = false;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(at, end - at);
		at = end + 1;
		if (line == "BYT;" || line.empty())
			continue;
		std::vector<std::string> field = Split(line, ':');
		if (field.size() < 6)
			continue;
		bool number = !field[0].empty();
		for (char c : field[0]) {
			if (c < '0' || c > '9')
				number = false;
		}
		if (!number) {
			disk->size = ParseBytes(field[1]);
			if (field.size() > 3 && !field[3].empty())
				disk->blockSize = static_cast<uint32_t>(ParseBytes(field[3]));
			if (field.size() > 5)
				disk->tableKind = field[5];
			disk->hasTable = disk->tableKind == "gpt" || disk->tableKind == "msdos";
			saw = true;
			continue;
		}
		BlockNode child;
		child.partNumber = static_cast<int>(ParseBytes(field[0]));
		child.offset = ParseBytes(field[1]);
		child.size = ParseBytes(field[3]);
		child.fsLinux = field.size() > 4 ? field[4] : std::string();
		child.partName = field.size() > 5 ? field[5] : std::string();
		child.path = disk->path;
		child.isFile = true;
		child.hasMedia = child.size > 0;
		child.blockSize = disk->blockSize;
		child.name = std::to_string(child.partNumber);
		disk->children.push_back(child);
		saw = true;
	}
	return saw && disk->hasTable;
}

struct FsTool {
	const char* pretty;
	const char* linuxType;
	const char* program;
	size_t labelMax;
	bool extFamily;
};

const FsTool kFsTools[] = {
	{"EXT2 File System", "ext2", "mkfs.ext2", 16, true},
	{"EXT3 File System", "ext3", "mkfs.ext3", 16, true},
	{"EXT4 File System", "ext4", "mkfs.ext4", 16, true},
	{"FAT32 File System", "vfat", "mkfs.vfat", 11, false},
	{"NTFS File System", "ntfs", "mkfs.ntfs", 32, false},
};

const FsTool*
FindFs(const std::string& pretty)
{
	for (const FsTool& tool : kFsTools) {
		if (pretty == tool.pretty)
			return &tool;
	}
	return nullptr;
}

int
WriteBack(const std::string& temp, const std::string& dest, int64_t offset, int64_t length)
{
	int in = open(temp.c_str(), O_RDONLY | O_CLOEXEC);
	if (in < 0)
		return errno;
	int out = open(dest.c_str(), O_RDWR | O_CLOEXEC);
	if (out < 0) {
		int error = errno;
		close(in);
		return error;
	}
	int64_t done = 0;
	while (done < length) {
		char buf[1024 * 1024];
		size_t chunk = sizeof(buf);
		if (static_cast<int64_t>(chunk) > length - done)
			chunk = static_cast<size_t>(length - done);
		ssize_t n = read(in, buf, chunk);
		if (n < 0) {
			int error = errno;
			close(in);
			close(out);
			return error;
		}
		if (n == 0)
			break;
		ssize_t wrote = 0;
		while (wrote < n) {
			ssize_t w = pwrite(out, buf + wrote, static_cast<size_t>(n - wrote),
				offset + done + wrote);
			if (w < 0) {
				int error = errno;
				close(in);
				close(out);
				return error;
			}
			wrote += w;
		}
		done += n;
	}
	close(in);
	close(out);
	return 0;
}

int
ExtractRange(const std::string& src, int64_t offset, int64_t length,
	const std::string& dest, int64_t destSize)
{
	int in = open(src.c_str(), O_RDONLY | O_CLOEXEC);
	if (in < 0)
		return errno;
	int out = open(dest.c_str(), O_RDWR | O_CLOEXEC);
	if (out < 0) {
		int error = errno;
		close(in);
		return error;
	}
	if (destSize < length)
		destSize = length;
	if (ftruncate(out, destSize) != 0) {
		int error = errno;
		close(in);
		close(out);
		return error;
	}
	int64_t done = 0;
	while (done < length) {
		char buf[1024 * 1024];
		size_t chunk = sizeof(buf);
		if (static_cast<int64_t>(chunk) > length - done)
			chunk = static_cast<size_t>(length - done);
		ssize_t n = pread(in, buf, chunk, offset + done);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			int error = errno;
			close(in);
			close(out);
			return error;
		}
		if (n == 0)
			break;
		ssize_t wrote = 0;
		while (wrote < n) {
			ssize_t w = pwrite(out, buf + wrote, static_cast<size_t>(n - wrote),
				done + wrote);
			if (w < 0) {
				if (errno == EINTR)
					continue;
				int error = errno;
				close(in);
				close(out);
				return error;
			}
			wrote += w;
		}
		done += n;
	}
	close(in);
	close(out);
	return done == length ? 0 : EIO;
}

int
FormatFileRange(const FsTool& tool, const std::string& program, const BlockNode& node,
	const std::string& label)
{
	char tempName[] = "/tmp/kanso-mkfs-XXXXXX";
	int tempFd = mkstemp(tempName);
	if (tempFd < 0)
		return errno;
	if (ftruncate(tempFd, node.size) != 0) {
		int error = errno;
		close(tempFd);
		unlink(tempName);
		return error;
	}
	close(tempFd);
	std::vector<std::string> args;
	args.push_back(program);
	if (tool.extFamily) {
		args.push_back("-F");
		args.push_back("-q");
		if (!label.empty()) {
			args.push_back("-L");
			args.push_back(label);
		}
	} else if (strcmp(tool.linuxType, "vfat") == 0) {
		args.push_back("-F");
		args.push_back("32");
		if (!label.empty()) {
			args.push_back("-n");
			args.push_back(label);
		}
	} else {
		args.push_back("-F");
		args.push_back("-Q");
		if (!label.empty()) {
			args.push_back("-L");
			args.push_back(label);
		}
	}
	args.push_back(tempName);
	ToolResult result = Run(args);
	if (result.status != 0) {
		unlink(tempName);
		return result.status;
	}
	int error = WriteBack(tempName, node.path, node.offset, node.size);
	unlink(tempName);
	return error;
}

int
FormatDirect(const FsTool& tool, const std::string& program, const std::string& path,
	int64_t offset, int64_t length, const std::string& label)
{
	std::vector<std::string> args;
	args.push_back(program);
	if (tool.extFamily) {
		args.push_back("-F");
		args.push_back("-q");
		args.push_back("-b");
		args.push_back("4096");
		if (!label.empty()) {
			args.push_back("-L");
			args.push_back(label);
		}
		if (offset > 0) {
			args.push_back("-E");
			args.push_back("offset=" + std::to_string(offset)
				+ ",lazy_itable_init=0,lazy_journal_init=0");
		}
		args.push_back(path);
		if (offset > 0 && length > 0)
			args.push_back(std::to_string(length / 4096));
	} else if (strcmp(tool.linuxType, "vfat") == 0) {
		args.push_back("-F");
		args.push_back("32");
		if (!label.empty()) {
			args.push_back("-n");
			args.push_back(label);
		}
		args.push_back(path);
	} else {
		args.push_back("-F");
		args.push_back("-Q");
		if (!label.empty()) {
			args.push_back("-L");
			args.push_back(label);
		}
		args.push_back(path);
	}
	return Run(args).status;
}

std::string
PartedBin()
{
	return Tool("parted");
}

enum class FsKind { None, Ext, Ntfs, Unsupported };

FsKind
KindFor(const std::string& fs)
{
	if (fs == "ext2" || fs == "ext3" || fs == "ext4")
		return FsKind::Ext;
	if (fs == "ntfs" || fs == "ntfs3")
		return FsKind::Ntfs;
	if (fs.empty())
		return FsKind::None;
	return FsKind::Unsupported;
}

int64_t
ParseAfter(const std::string& text, const char* marker)
{
	size_t at = text.find(marker);
	if (at == std::string::npos)
		return -1;
	at += strlen(marker);
	while (at < text.size() && (text[at] == ' ' || text[at] == '\t'
			|| text[at] == ':'))
		at++;
	return strtoll(text.c_str() + at, nullptr, 10);
}

bool
CurrentlyMounted(const BlockNode& node)
{
	if (node.mounted)
		return true;
	for (const MountRow& row : ReadMounts()) {
		if (row.point.empty())
			continue;
		if (row.source == node.path || Canonical(row.source) == Canonical(node.path))
			return true;
	}
	return false;
}

struct WorkFile {
	std::string path;
	bool owned = false;
	~WorkFile()
	{
		if (owned && !path.empty())
			unlink(path.c_str());
	}
};

int
OpenContent(const BlockNode& node, int64_t bytes, WorkFile* work)
{
	if (!(node.isFile && node.offset > 0)) {
		work->path = node.path;
		work->owned = false;
		return 0;
	}
	char name[] = "/tmp/kanso-resize-XXXXXX";
	int fd = mkstemp(name);
	if (fd < 0)
		return errno;
	close(fd);
	work->path = name;
	work->owned = true;
	return ExtractRange(node.path, node.offset, node.size, name, bytes);
}

int
ExtMinimum(const std::string& dev, int64_t* bytes, bool* found)
{
	*found = false;
	std::string tool = Tool("resize2fs");
	if (tool.empty())
		return ENOENT;
	ToolResult result = Run({tool, "-f", "-P", dev});
	std::string text = result.out + "\n" + result.err;
	if (text.find("superblock") != std::string::npos
		|| text.find("magic") != std::string::npos)
		return 0;
	if (result.status != 0) {
		Report("resize2fs", result);
		return result.status;
	}
	int64_t blocks = ParseAfter(text, "filesystem:");
	if (blocks <= 0)
		return EIO;
	int64_t blockSize = 4096;
	std::string tune = Tool("tune2fs");
	if (!tune.empty()) {
		ToolResult info = Run({tune, "-l", dev});
		int64_t parsed = ParseAfter(info.out, "Block size:");
		if (parsed > 0)
			blockSize = parsed;
	}
	*bytes = blocks * blockSize;
	*found = true;
	return 0;
}

int
NtfsMinimum(const std::string& dev, int64_t* bytes, bool* found)
{
	*found = false;
	std::string tool = Tool("ntfsresize");
	if (tool.empty())
		return ENOENT;
	ToolResult result = Run({tool, "-f", "-P", "--info", dev});
	std::string text = result.out + "\n" + result.err;
	if (text.find("NTFS") != std::string::npos && result.status != 0)
		return 0;
	int64_t parsed = ParseAfter(text, "resize at ");
	if (parsed <= 0) {
		if (result.status != 0) {
			Report("ntfsresize", result);
			return result.status;
		}
		return EIO;
	}
	*bytes = parsed;
	*found = true;
	return 0;
}

int
ResizeExt(const std::string& dev, int64_t newSize)
{
	std::string tool = Tool("resize2fs");
	if (tool.empty())
		return ENOENT;
	if (newSize % 1024 != 0)
		return EINVAL;
	ToolResult result = Run({tool, "-f", dev,
		std::to_string(newSize / 1024) + "K"});
	if (result.status != 0)
		Report("resize2fs", result);
	return result.status;
}

int
ResizeNtfs(const std::string& dev, int64_t newSize)
{
	std::string tool = Tool("ntfsresize");
	if (tool.empty())
		return ENOENT;
	ToolResult result = Run({tool, "-f", "-f", "-P", "--size",
		std::to_string(newSize), dev});
	if (result.status != 0)
		Report("ntfsresize", result);
	return result.status;
}

int
ResizeContent(const BlockNode& node, int64_t newSize)
{
	FsKind kind = KindFor(node.fsLinux);
	if (kind != FsKind::Ext && kind != FsKind::Ntfs)
		return EINVAL;
	int64_t span = node.size > newSize ? node.size : newSize;
	WorkFile work;
	int error = OpenContent(node, span, &work);
	if (error != 0)
		return error;
	if (kind == FsKind::Ext)
		error = ResizeExt(work.path, newSize);
	else
		error = ResizeNtfs(work.path, newSize);
	if (error != 0)
		return error;
	if (!work.owned)
		return 0;
	return WriteBack(work.path, node.path, node.offset, newSize);
}

int
ResizeTable(const BlockNode& parent, int number, int64_t start, int64_t newSize)
{
	std::string parted = PartedBin();
	if (parted.empty())
		return ENOENT;
	if (number <= 0 || newSize < kMinGap || start < 0)
		return EINVAL;
	int64_t usable = parent.tableKind == "gpt" ? parent.size - kMiB : parent.size;
	if (start + newSize > usable)
		return EINVAL;
	int64_t end = start + newSize - 1;
	// Script mode cancels a shrink instead of asking. The end byte is
	// inclusive, same as mkpart. "Yes" answers the shrink warning; a grow
	// does not read it.
	ToolResult result = Run({parted, "---pretend-input-tty", "--align", "none",
		parent.path, "unit", "B", "resizepart", std::to_string(number),
		std::to_string(end) + "B"}, "Yes\n");
	Report("resizepart", result);
	if (result.status != 0)
		return result.status;
	if (!parent.isFile) {
		std::string probe = Tool("partprobe");
		if (!probe.empty())
			Run({probe, parent.path});
	}
	return 0;
}

}  // namespace

BlockCatalog&
BlockCatalog::Get()
{
	static BlockCatalog catalog;
	return catalog;
}

int32_t
BlockCatalog::IdFor(const std::string& key)
{
	std::lock_guard<std::mutex> guard(gLock);
	for (const auto& item : gIds) {
		if (item.first == key)
			return item.second;
	}
	int32_t id = gNextId++;
	if (gNextId < 1)
		gNextId = 1;
	gIds.emplace_back(key, id);
	return id;
}

std::string
BlockCatalog::BootPartition()
{
	static std::string cached;
	static bool ready = false;
	if (ready)
		return cached;
	for (const MountRow& row : ReadMounts()) {
		if (row.point != "/")
			continue;
		std::string source = row.source;
		if (source.empty() || source == "/dev/root" || access(source.c_str(), F_OK) != 0) {
			std::string mapped = NodeForRdev(row.major, row.minor);
			if (!mapped.empty())
				source = mapped;
		}
		cached = Canonical(source);
		break;
	}
	ready = true;
	return cached;
}

bool
BlockCatalog::WriteProtected(const std::string& path)
{
	std::string boot = BootPartition();
	std::string canon = Canonical(path);
	if (boot.empty()) {
		struct stat st;
		if (stat(canon.c_str(), &st) == 0 && S_ISBLK(st.st_mode))
			return true;
		return false;
	}
	std::string bootDisk = DiskName(boot);
	std::string disk = DiskName(canon);
	if (!bootDisk.empty() && !disk.empty() && disk == bootDisk)
		return true;
	if (canon == boot)
		return true;
	return false;
}

bool
BlockCatalog::UnmountProtected(const std::string& path, const std::string& point)
{
	if (point == "/")
		return true;
	std::string boot = BootPartition();
	if (boot.empty())
		return point == "/";
	return Canonical(path) == boot;
}

int
BlockCatalog::RefuseWrite(const std::string& path)
{
	if (path.empty())
		return EINVAL;
	if (!WriteProtected(path))
		return 0;
	fprintf(stderr, "disk: refused to modify the boot disk %s\n",
		Canonical(path).c_str());
	return EPERM;
}

std::vector<BlockNode>
BlockCatalog::Scan()
{
	std::vector<std::string> files;
	{
		std::lock_guard<std::mutex> guard(gLock);
		files = gFiles;
	}
	std::vector<MountRow> mounts = ReadMounts();
	std::string boot = BootPartition();
	std::string bootDisk = DiskName(boot);
	std::vector<std::string> names = ListBlock();
	std::vector<BlockNode> disks;
	std::vector<BlockNode> parts;
	for (const std::string& name : names) {
		if (Skipped(name))
			continue;
		BlockNode node;
		ReadSysfsNode(name, &node);
		if (node.size <= 0 && !node.optical)
			continue;
		std::string diskName = DiskName(node.path);
		node.bootDisk = !bootDisk.empty() && diskName == bootDisk;
		node.bootPartition = !boot.empty() && Canonical(node.path) == boot;
		ApplyMount(&node, mounts);
		ApplyProbe(&node);
		if (node.fsLinux == "iso9660" || node.fsLinux == "udf")
			node.readOnly = true;
		if (node.partNumber == 0)
			disks.push_back(node);
		else
			parts.push_back(node);
	}
	for (BlockNode& disk : disks) {
		disk.isDevice = true;
		disk.hasTable = false;
		for (const BlockNode& part : parts) {
			if (DiskName(part.path) != disk.name)
				continue;
			disk.hasTable = true;
			BlockNode child = part;
			child.isDevice = false;
			child.bootDisk = disk.bootDisk;
			child.id = IdFor("dev:" + child.path);
			disk.children.push_back(child);
		}
		std::sort(disk.children.begin(), disk.children.end(),
			[](const BlockNode& a, const BlockNode& b) {
				return a.offset < b.offset;
			});
		if (disk.hasTable && disk.tableKind.empty() && Readable(disk.path)) {
			std::string parted = PartedBin();
			if (!parted.empty()) {
				ToolResult result = Run({parted, "-s", "-m", disk.path, "unit", "B", "print"});
				BlockNode parsed;
				parsed.path = disk.path;
				if (ParseParted(result.out, &parsed))
					disk.tableKind = parsed.tableKind;
			}
		}
		if (disk.model.empty())
			disk.model = disk.name;
		disk.id = IdFor("dev:" + disk.path);
	}

	for (const std::string& file : files) {
		BlockNode disk;
		disk.path = file;
		disk.isFile = true;
		disk.isDevice = true;
		disk.name = BaseName(file);
		disk.model = disk.name;
		struct stat st;
		if (stat(file.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
			continue;
		disk.size = static_cast<int64_t>(st.st_size);
		disk.hasMedia = disk.size > 0;
		disk.blockSize = 512;
		std::string parted = PartedBin();
		bool parsed = false;
		if (!parted.empty()) {
			ToolResult result = Run({parted, "-s", "-m", file, "unit", "B", "print"});
			parsed = ParseParted(result.out, &disk);
		}
		if (!parsed)
			ApplyProbe(&disk);
		for (BlockNode& child : disk.children) {
			child.isFile = true;
			child.isDevice = false;
			child.bootDisk = false;
			ApplyMount(&child, mounts);
			ApplyProbe(&child);
			child.id = IdFor("part:" + file + "@" + std::to_string(child.offset));
		}
		ApplyMount(&disk, mounts);
		if (disk.fsLinux == "iso9660" || disk.fsLinux == "udf")
			disk.readOnly = true;
		disk.id = IdFor("file:" + file);
		disks.push_back(disk);
	}
	return disks;
}

std::string
BlockCatalog::PrettyForFs(const std::string& linuxType) const
{
	if (linuxType == "ext2")
		return "EXT2 File System";
	if (linuxType == "ext3")
		return "EXT3 File System";
	if (linuxType == "ext4")
		return "EXT4 File System";
	if (linuxType == "vfat" || linuxType == "fat" || linuxType == "msdos")
		return "FAT32 File System";
	if (linuxType == "ntfs" || linuxType == "ntfs3")
		return "NTFS File System";
	if (linuxType == "iso9660")
		return "ISO9660 File System";
	if (linuxType == "udf")
		return "UDF File System";
	if (linuxType == "btrfs")
		return "Btrfs File System";
	if (linuxType == "exfat")
		return "exFAT File System";
	if (linuxType == "swap")
		return "Linux Swap";
	if (linuxType == "crypto_LUKS")
		return "LUKS";
	return linuxType;
}

std::string
BlockCatalog::PrettyForTable(const std::string& kind) const
{
	if (kind == "gpt")
		return "GUID Partition Map";
	if (kind == "msdos")
		return "Intel Partition Map";
	if (kind.empty())
		return "Unrecognized";
	return kind;
}

std::vector<DiskSystemDesc>
BlockCatalog::Systems() const
{
	std::vector<DiskSystemDesc> systems;
	for (const FsTool& tool : kFsTools) {
		if (Tool(tool.program).empty())
			continue;
		DiskSystemDesc desc;
		desc.name = tool.linuxType;
		desc.shortName = tool.linuxType;
		desc.pretty = tool.pretty;
		desc.fileSystem = true;
		desc.initializing = true;
		desc.contentName = true;
		desc.writing = true;
		systems.push_back(desc);
	}
	if (!PartedBin().empty()) {
		DiskSystemDesc gpt;
		gpt.name = "GPT Partition Map";
		gpt.shortName = "gpt";
		gpt.pretty = "GUID Partition Map";
		gpt.initializing = true;
		gpt.creatingChild = true;
		gpt.deletingChild = true;
		gpt.settingName = true;
		gpt.writing = true;
		systems.push_back(gpt);
		DiskSystemDesc mbr;
		mbr.name = "Intel Partition Map";
		mbr.shortName = "msdos";
		mbr.pretty = "Intel Partition Map";
		mbr.initializing = true;
		mbr.creatingChild = true;
		mbr.deletingChild = true;
		mbr.settingName = true;
		mbr.writing = true;
		systems.push_back(mbr);
	}
	return systems;
}

int32_t
BlockCatalog::RegisterFile(const std::string& path)
{
	struct stat st;
	if (stat(path.c_str(), &st) != 0)
		return -errno;
	if (!S_ISREG(st.st_mode))
		return -EINVAL;
	std::string canon = Canonical(path);
	{
		std::lock_guard<std::mutex> guard(gLock);
		if (std::find(gFiles.begin(), gFiles.end(), canon) == gFiles.end())
			gFiles.push_back(canon);
	}
	for (const BlockNode& node : Scan()) {
		if (node.isFile && node.isDevice && node.path == canon)
			return node.id;
	}
	return -ENOENT;
}

int
BlockCatalog::UnregisterFile(const std::string& path)
{
	std::string canon = Canonical(path);
	std::lock_guard<std::mutex> guard(gLock);
	auto it = std::find(gFiles.begin(), gFiles.end(), canon);
	if (it == gFiles.end())
		return ENOENT;
	gFiles.erase(it);
	return 0;
}

int
BlockCatalog::UnregisterFile(int32_t id)
{
	std::string path;
	for (const BlockNode& node : Scan()) {
		if (node.id == id && node.isFile && node.isDevice) {
			path = node.path;
			break;
		}
	}
	if (path.empty())
		return ENOENT;
	return UnregisterFile(path);
}

int
BlockCatalog::Mount(const BlockNode& node)
{
	if (node.mounted)
		return 0;
	if (geteuid() != 0 && !node.isFile && node.path.compare(0, 5, "/dev/") == 0) {
		std::vector<std::string> lines;
		lines.push_back("MOUNT\t" + node.path);
		int status = 0;
		std::string text;
		if (!DiskHelper(lines, &status, &text)) {
			Remember("This partition could not be mounted. The disk helper is not running.");
			return EPERM;
		}
		if (status != 0) {
			if (text.empty())
				text = "This partition could not be mounted.";
			Remember(text);
			return status;
		}
		Remember("");
		return 0;
	}
	if (DeniedFs(node.fsLinux)) {
		Remember("This partition has no filesystem that can be mounted.");
		return EINVAL;
	}
	if (WriteProtected(node.path) || UnmountProtected(node.path, node.mountPoint)) {
		fprintf(stderr, "disk: refused to mount the boot disk %s\n",
			Canonical(node.path).c_str());
		return EPERM;
	}
	std::string fs = MountType(node.fsLinux);
	if (fs.empty())
		return ENODEV;
	uid_t uid = 0;
	gid_t gid = 0;
	if (!ReadActiveAccount(&uid, &gid)) {
		fprintf(stderr, "disk: no signed-in user; %s was not mounted\n",
			node.path.c_str());
		return EPERM;
	}
	std::string home;
	if (!EnsureVolumeHome(uid, gid, &home))
		return errno == 0 ? EIO : errno;
	std::vector<std::string> taken = TakenPoints(ReadMounts(), home);
	std::string point = MountPointFor(home, node.label, node.name, taken);
	bool created = mkdir(point.c_str(), 0755) == 0;
	if (!created && errno != EEXIST)
		return errno;
	unsigned long flags = MountFlagsFor(node.readOnly, fs);
	std::string data = MountDataFor(fs, uid, gid);
	const char* options = data.empty() ? nullptr : data.c_str();
	std::string source = node.path;
	std::string loop;
	if (node.isFile) {
		int error = AttachLoop(node, &loop);
		if (error != 0) {
			if (created)
				rmdir(point.c_str());
			return error;
		}
		source = loop;
	}
	bool readOnlyFallback = false;
	if (mount(source.c_str(), point.c_str(), fs.c_str(), flags, options) != 0) {
		int error = errno;
		if ((flags & MS_RDONLY) == 0 && MountRetriesReadOnly(fs)) {
			flags |= MS_RDONLY;
			if (mount(source.c_str(), point.c_str(), fs.c_str(), flags, options) == 0)
				readOnlyFallback = true;
		}
		if (!readOnlyFallback) {
			if (!loop.empty())
				DetachLoop(loop);
			if (created)
				rmdir(point.c_str());
			return error;
		}
	}
	LiveMount live;
	live.path = node.path;
	live.offset = node.offset;
	live.point = point;
	live.loop = loop;
	live.created = created;
	{
		std::lock_guard<std::mutex> guard(gLock);
		gLive.push_back(live);
		if (readOnlyFallback)
			gDirtyPaths.push_back(node.path);
	}
	fprintf(stderr, "disk: mounted %s at %s (%s%s)\n", source.c_str(),
		point.c_str(), fs.c_str(), readOnlyFallback ? ", read-only" : "");
	return 0;
}

bool
BlockCatalog::TakeDirtyReadOnly(const std::string& path)
{
	std::lock_guard<std::mutex> guard(gLock);
	std::string canon = Canonical(path);
	for (auto it = gDirtyPaths.begin(); it != gDirtyPaths.end(); ++it) {
		if (*it == path || *it == canon || Canonical(*it) == canon) {
			gDirtyPaths.erase(it);
			return true;
		}
	}
	return false;
}

int
BlockCatalog::Unmount(const BlockNode& node, bool force)
{
	std::string point = node.mountPoint;
	std::string loop;
	bool created = false;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (const LiveMount& live : gLive) {
			if (live.path == node.path && live.offset == node.offset) {
				if (point.empty())
					point = live.point;
				loop = live.loop;
				created = live.created;
			}
		}
	}
	if (point.empty()) {
		for (const MountRow& row : ReadMounts()) {
			if (row.source == node.path || Canonical(row.source) == Canonical(node.path)) {
				point = row.point;
				break;
			}
		}
	}
	if (point.empty())
		return EINVAL;
	if (geteuid() != 0 && !node.isFile && node.path.compare(0, 5, "/dev/") == 0) {
		std::vector<std::string> lines;
		lines.push_back("UMOUNT\t" + node.path);
		int status = 0;
		std::string text;
		if (!DiskHelper(lines, &status, &text)) {
			Remember("This partition could not be unmounted. The disk helper is not running.");
			return EPERM;
		}
		if (status != 0) {
			if (text.empty())
				text = "This partition could not be unmounted.";
			Remember(text);
			return status;
		}
		Remember("");
		return 0;
	}
	if (UnmountProtected(node.path, point)) {
		fprintf(stderr, "disk: refused to unmount the boot volume %s\n",
			point.c_str());
		return EPERM;
	}
	// A clean unmount writes the cache back first. A forced unmount does
	// not: the caller already decided the disk will not answer.
	if (!force)
		sync();
	int error = 0;
	bool done = false;
	for (int attempt = 0; attempt < 8; attempt++) {
		int flags = 0;
		if (force && attempt > 0)
			flags = MNT_FORCE;
		if (umount2(point.c_str(), flags) == 0) {
			done = true;
			break;
		}
		error = errno;
		if (error != EBUSY)
			break;
		usleep(25000);
	}
	if (!done && force && error == EBUSY) {
		if (umount2(point.c_str(), MNT_DETACH) == 0)
			done = true;
		else
			error = errno;
	}
	if (!done)
		return error == 0 ? EIO : error;
	if (!loop.empty())
		DetachLoop(loop);
	{
		std::lock_guard<std::mutex> guard(gLock);
		gLive.erase(std::remove_if(gLive.begin(), gLive.end(),
			[&](const LiveMount& live) {
				return live.path == node.path && live.offset == node.offset;
			}), gLive.end());
	}
	if (created || IsVolumeLeaf(point))
		rmdir(point.c_str());
	fprintf(stderr, "disk: unmounted %s\n", point.c_str());
	return 0;
}

int
BlockCatalog::Eject(const BlockNode& node)
{
	if (!node.optical)
		return EINVAL;
	if (RefuseWrite(node.path) != 0)
		return EPERM;
	int fd = open(node.path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return errno;
	int rc = ioctl(fd, CDROMEJECT, 0);
	int error = errno;
	close(fd);
	if (rc != 0)
		return error == 0 ? EIO : error;
	return 0;
}

int
BlockCatalog::Format(const BlockNode& node, const std::string& pretty,
	const std::string& label)
{
	int refused = RefuseWrite(node.path);
	if (refused != 0)
		return refused;
	const FsTool* tool = FindFs(pretty);
	if (tool == nullptr)
		return EINVAL;
	std::string program = Tool(tool->program);
	if (program.empty())
		return ENOENT;
	if (node.size < kMinGap)
		return ENOSPC;
	std::string name = Clip(label, tool->labelMax);
	int status = 0;
	if (node.isFile && node.offset > 0 && !tool->extFamily)
		status = FormatFileRange(*tool, program, node, name);
	else {
		int64_t offset = (node.isFile && node.offset > 0) ? node.offset : 0;
		int64_t length = offset > 0 ? node.size : 0;
		status = FormatDirect(*tool, program, node.path, offset, length, name);
	}
	if (status != 0)
		fprintf(stderr, "disk: format %s failed (%d)\n", node.path.c_str(), status);
	return status;
}

std::string
BlockCatalog::LastFailure() const
{
	std::lock_guard<std::mutex> guard(gLock);
	return gFailure;
}

int
BlockCatalog::SetupRecommended(const std::string& path, const std::string& label,
	std::string* message)
{
	std::string use = label.empty() ? std::string("Kanso") : label;
	std::vector<std::string> lines;
	lines.push_back("SETUP\t" + path + "\t" + use);
	int status = 0;
	std::string text;
	if (!DiskHelper(lines, &status, &text)) {
		status = EPERM;
		text = "This disk could not be changed. The disk helper is not running.";
	}
	if (text.empty())
		text = status == 0
			? "This disk is ready."
			: "This disk was not changed. The disk helper did not say why.";
	Remember(status == 0 ? std::string() : text);
	if (message != nullptr)
		*message = text;
	return status;
}

int
BlockCatalog::CreateTable(const BlockNode& node, const std::string& pretty)
{
	int refused = RefuseWrite(node.path);
	if (refused != 0)
		return refused;
	std::string parted = PartedBin();
	if (parted.empty())
		return ENOENT;
	const char* kind = nullptr;
	if (pretty == "GUID Partition Map")
		kind = "gpt";
	else if (pretty == "Intel Partition Map")
		kind = "msdos";
	else
		return EINVAL;
	ToolResult result = Run({parted, "-s", "--align", "none", node.path,
		"mklabel", kind});
	Report("mklabel", result);
	return result.status;
}

int
BlockCatalog::CreatePartition(const BlockNode& parent, int64_t start, int64_t size,
	const std::string& partedType, const std::string& name)
{
	int refused = RefuseWrite(parent.path);
	if (refused != 0)
		return refused;
	std::string parted = PartedBin();
	if (parted.empty())
		return ENOENT;
	if (size < kMinGap)
		return ENOSPC;
	int64_t end = start + size - 1;
	if (end < start || end >= parent.size)
		return EINVAL;
	std::string label = Clip(name, 36);
	if (label.empty())
		label = "Partition";
	std::string type = partedType.empty() ? "ext4" : partedType;
	std::string startText = std::to_string(start) + "B";
	std::string endText = std::to_string(end) + "B";
	// GPT takes the partition name as the part-type. MSDOS takes
	// primary/logical/extended, so the name is applied afterwards.
	ToolResult result;
	if (parent.tableKind == "msdos") {
		result = Run({parted, "-s", "--align", "none", parent.path,
			"unit", "B", "mkpart", "primary", type, startText, endText});
	} else {
		result = Run({parted, "-s", "--align", "none", parent.path,
			"unit", "B", "mkpart", label, type, startText, endText});
	}
	Report("mkpart", result);
	return result.status;
}

int
BlockCatalog::DeletePartition(const BlockNode& parent, int number)
{
	int refused = RefuseWrite(parent.path);
	if (refused != 0)
		return refused;
	std::string parted = PartedBin();
	if (parted.empty())
		return ENOENT;
	if (number <= 0)
		return EINVAL;
	ToolResult result = Run({parted, "-s", parent.path, "rm",
		std::to_string(number)});
	Report("rm", result);
	return result.status;
}

int
BlockCatalog::RenamePartition(const BlockNode& parent, int number,
	const std::string& name)
{
	int refused = RefuseWrite(parent.path);
	if (refused != 0)
		return refused;
	std::string parted = PartedBin();
	if (parted.empty())
		return ENOENT;
	if (number <= 0)
		return EINVAL;
	std::string label = Clip(name, 36);
	if (label.empty())
		return EINVAL;
	ToolResult result = Run({parted, "-s", parent.path, "name",
		std::to_string(number), label});
	Report("name", result);
	return result.status;
}

int
BlockCatalog::MinimumSize(const BlockNode& node, int64_t* minimum, bool* filesystem)
{
	if (minimum == nullptr)
		return EINVAL;
	*minimum = kMinGap;
	if (filesystem != nullptr)
		*filesystem = false;
	if (CurrentlyMounted(node))
		return EBUSY;
	int refused = RefuseWrite(node.path);
	if (refused != 0)
		return refused;
	FsKind kind = KindFor(node.fsLinux);
	if (kind == FsKind::Unsupported)
		return EOPNOTSUPP;
	if (kind == FsKind::None)
		return 0;
	WorkFile work;
	int64_t span = node.size > kMinGap ? node.size : kMinGap;
	int error = OpenContent(node, span, &work);
	if (error != 0)
		return error;
	int64_t bytes = 0;
	bool found = false;
	if (kind == FsKind::Ext)
		error = ExtMinimum(work.path, &bytes, &found);
	else
		error = NtfsMinimum(work.path, &bytes, &found);
	if (error != 0)
		return error;
	if (!found)
		return 0;
	if (bytes < kMinGap)
		bytes = kMinGap;
	*minimum = AlignUp(bytes);
	if (filesystem != nullptr)
		*filesystem = true;
	return 0;
}

int
BlockCatalog::Resize(const BlockNode& parent, const BlockNode& child, int64_t newSize)
{
	if (child.partNumber <= 0)
		return EINVAL;
	if (CurrentlyMounted(child))
		return EBUSY;
	int refused = RefuseWrite(parent.path);
	if (refused != 0)
		return refused;
	if (newSize == child.size)
		return 0;
	bool hasFilesystem = false;
	int64_t minimum = 0;
	int error = MinimumSize(child, &minimum, &hasFilesystem);
	if (error != 0)
		return error;
	if (newSize < minimum)
		return ENOSPC;
	auto rollBack = [](int back) {
		if (back != 0)
			fprintf(stderr, "disk: resize rollback failed (%d)\n", back);
	};
	if (!hasFilesystem)
		return ResizeTable(parent, child.partNumber, child.offset, newSize);
	if (newSize < child.size) {
		error = ResizeContent(child, newSize);
		if (error != 0)
			return error;
		error = ResizeTable(parent, child.partNumber, child.offset, newSize);
		if (error != 0)
			rollBack(ResizeContent(child, child.size));
		return error;
	}
	error = ResizeTable(parent, child.partNumber, child.offset, newSize);
	if (error != 0)
		return error;
	error = ResizeContent(child, newSize);
	if (error != 0)
		rollBack(ResizeTable(parent, child.partNumber, child.offset, child.size));
	return error;
}

std::vector<std::pair<int64_t, int64_t>>
BlockCatalog::Free(const BlockNode& node) const
{
	std::vector<std::pair<int64_t, int64_t>> spaces;
	if (!node.hasTable || node.size <= 0)
		return spaces;
	int64_t begin = kMiB;
	int64_t end = node.tableKind == "msdos" ? node.size : node.size - kMiB;
	if (end - begin < kMinGap)
		return spaces;
	std::vector<std::pair<int64_t, int64_t>> used;
	for (const BlockNode& child : node.children) {
		if (child.size > 0)
			used.emplace_back(child.offset, child.offset + child.size);
	}
	std::sort(used.begin(), used.end());
	int64_t cursor = begin;
	auto addGap = [&spaces](int64_t from, int64_t to) {
		int64_t start = AlignUp(from);
		int64_t stop = AlignDown(to);
		if (stop - start >= kMinGap)
			spaces.emplace_back(start, stop - start);
	};
	for (const auto& range : used) {
		addGap(cursor, range.first);
		if (range.second > cursor)
			cursor = range.second;
	}
	addGap(cursor, end);
	return spaces;
}

}  // namespace disk
}  // namespace kanso
