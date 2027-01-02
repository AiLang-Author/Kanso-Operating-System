#include "jail_gpu.h"

#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/seccomp.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace kanso::jail {

namespace {

// DRM ioctls have the type 'd'. The numbers are the kernel's, from drm.h
// and amdgpu_drm.h, which are not in every build's headers.
constexpr unsigned kDrmType = 'd';

constexpr unsigned char kCore[] = {
	0x00,  // VERSION
	0x09,  // GEM_CLOSE
	0x0c,  // GET_CAP
	0x2d, 0x2e,  // PRIME_HANDLE_TO_FD, PRIME_FD_TO_HANDLE
	0xbf, 0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5,  // SYNCOBJ_*
	0xca, 0xcb, 0xcc, 0xcd,  // SYNCOBJ timeline
};

// Left out: 0x51 GEM_USERPTR (gives the card the program's own pages, and
// has had the worst bugs), 0x53 VM (reserves an address space slot for
// profilers), 0x55 SCHED (changes another program's priority).
constexpr unsigned char kAmdgpu[] = {
	0x40, 0x41, 0x42,  // GEM_CREATE, GEM_MMAP, CTX
	0x43, 0x44, 0x45,  // BO_LIST, CS, INFO
	0x46, 0x47, 0x48,  // GEM_METADATA, GEM_WAIT_IDLE, GEM_VA
	0x49, 0x50,        // WAIT_CS, GEM_OP
	0x52, 0x54,        // WAIT_FENCES, FENCE_TO_HANDLE
};

bool
ReadFile(const std::string& path, std::string* out)
{
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	char buf[4096];
	ssize_t n = read(fd, buf, sizeof(buf));
	close(fd);
	if (n < 0)
		return false;
	out->assign(buf, static_cast<size_t>(n));
	return true;
}

bool
WriteFile(const std::string& path, const std::string& text)
{
	int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0444);
	if (fd < 0)
		return false;
	ssize_t n = write(fd, text.data(), text.size());
	return close(fd) == 0 && n == static_cast<ssize_t>(text.size());
}

bool
MakePath(const std::string& path)
{
	for (size_t at = path.find('/', 1); ; at = path.find('/', at + 1)) {
		std::string part = path.substr(0, at);
		if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST)
			return false;
		if (at == std::string::npos)
			return true;
	}
}

std::string
LinkName(const std::string& path)
{
	char link[PATH_MAX];
	ssize_t n = readlink(path.c_str(), link, sizeof(link));
	if (n <= 0 || n == static_cast<ssize_t>(sizeof(link)))
		return "";
	std::string text(link, static_cast<size_t>(n));
	return text.substr(text.rfind('/') + 1);
}

// The node's minor, or -1 when name is not renderD<number>.
int
RenderMinor(const char* name)
{
	constexpr char kPrefix[] = "renderD";
	if (strncmp(name, kPrefix, strlen(kPrefix)) != 0)
		return -1;
	const char* digits = name + strlen(kPrefix);
	if (*digits == '\0' || strlen(digits) > 3
		|| strspn(digits, "0123456789") != strlen(digits))
		return -1;
	return atoi(digits);
}

bool
ReadGpu(const std::string& sys, const std::string& node, Gpu* gpu)
{
	const std::string entry = sys + "/class/drm/" + node;
	char real[PATH_MAX];
	if (realpath((entry + "/device").c_str(), real) == nullptr)
		return false;
	const std::string device = real;
	char top[PATH_MAX];
	if (realpath(sys.c_str(), top) == nullptr
		|| device.compare(0, strlen(top), top) != 0)
		return false;
	gpu->node = node;
	gpu->device = "/sys" + device.substr(strlen(top));
	gpu->driver = LinkName(device + "/driver");
	if (LinkName(device + "/subsystem") != "pci"
		|| GpuFilter(gpu->driver).empty()
		|| !ReadFile(entry + "/dev", &gpu->number))
		return false;
	while (!gpu->number.empty() && gpu->number.back() == '\n')
		gpu->number.pop_back();
	if (gpu->number.empty()
		|| gpu->number.find_first_not_of("0123456789:") != std::string::npos)
		return false;
	gpu->files.clear();
	for (const char* name : {"vendor", "device", "subsystem_vendor",
			"subsystem_device", "revision", "uevent"}) {
		std::string text;
		if (!ReadFile(device + "/" + name, &text))
			return false;
		gpu->files.push_back({name, text});
	}
	return true;
}

}  // namespace

bool
JailWantsGpu(const std::string& id, const std::string& binary)
{
	return id == "iceweasel" && binary == "/usr/lib/iceweasel/iceweasel";
}

bool
FindGpu(const std::string& sys, Gpu* gpu)
{
	DIR* dir = opendir((sys + "/class/drm").c_str());
	if (dir == nullptr)
		return false;
	int best = -1;
	bool bestBoot = false;
	while (dirent* entry = readdir(dir)) {
		int minor = RenderMinor(entry->d_name);
		Gpu one;
		if (minor < 0 || !ReadGpu(sys, entry->d_name, &one))
			continue;
		std::string text;
		bool boot = ReadFile(sys + "/class/drm/" + entry->d_name
			+ "/device/boot_vga", &text) && text[0] == '1';
		if (best >= 0 && (bestBoot != boot ? bestBoot : best < minor))
			continue;
		best = minor;
		bestBoot = boot;
		*gpu = one;
	}
	closedir(dir);
	return best >= 0;
}

bool
BuildGpuSys(const std::string& root, const Gpu& gpu)
{
	const std::string device = root + gpu.device;
	const std::string node = gpu.device + "/drm/" + gpu.node;
	if (!MakePath(root + node) || !MakePath(root + "/sys/dev/char"))
		return false;
	for (const auto& file : gpu.files) {
		if (!WriteFile(device + "/" + file.first, file.second))
			return false;
	}
	// libdrm reads only the last part of the subsystem link.
	return symlink("/sys/bus/pci", (device + "/subsystem").c_str()) == 0
		&& symlink(gpu.device.c_str(), (root + node + "/device").c_str()) == 0
		&& symlink(node.c_str(),
			(root + "/sys/dev/char/" + gpu.number).c_str()) == 0;
}

std::vector<sock_filter>
GpuFilter(const std::string& driver)
{
	std::vector<sock_filter> f;
	if (driver != "amdgpu")
		return f;
	auto stmt = [&](unsigned short code, unsigned k) {
		f.push_back(BPF_STMT(code, k));
	};
	// Skips the next instruction unless the value equals k.
	auto unless = [&](unsigned k) {
		f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, k, 0, 1));
	};
	auto require = [&](unsigned k) {
		f.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, k, 1, 0));
		f.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
	};
	// The jail's own filter has already refused every other ABI.
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	require(SYS_ioctl);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1]));
	stmt(BPF_ALU | BPF_AND | BPF_K, 0xff00);
	require(kDrmType << 8);
	stmt(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1]));
	stmt(BPF_ALU | BPF_AND | BPF_K, 0xff);
	for (unsigned char nr : kCore) {
		unless(nr);
		stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	}
	for (unsigned char nr : kAmdgpu) {
		unless(nr);
		stmt(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	}
	stmt(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES);
	return f;
}

}  // namespace kanso::jail
