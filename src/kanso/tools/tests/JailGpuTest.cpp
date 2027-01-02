#include "jail_gpu.h"

#include <gtest/gtest.h>

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <linux/seccomp.h>
#include <sstream>
#include <sys/syscall.h>

using kanso::jail::Gpu;
namespace fs = std::filesystem;

namespace {

std::string
Text(const fs::path& path)
{
	std::ifstream in(path);
	std::stringstream out;
	out << in.rdbuf();
	return out.str();
}

// A made /sys with PCI cards.
class JailGpu : public testing::Test {
protected:
	void SetUp() override
	{
		char name[] = "/tmp/jailgpuXXXXXX";
		ASSERT_NE(mkdtemp(name), nullptr);
		dir = name;
		sys = (dir / "sys").string();
		fs::create_directories(dir / "sys/class/drm");
	}
	void TearDown() override { fs::remove_all(dir); }

	void Card(const std::string& slot, int minor, const std::string& driver,
		bool boot, const std::string& bus = "pci")
	{
		fs::path dev = dir / "sys/devices/pci0000:00" / slot;
		std::string node = "renderD" + std::to_string(minor);
		fs::create_directories(dev / "drm" / node);
		for (const char* file : {"vendor", "device", "subsystem_vendor",
				"subsystem_device", "revision", "uevent"})
			std::ofstream(dev / file) << file << " of " << slot << "\n";
		std::ofstream(dev / "config") << "private";
		std::ofstream(dev / "boot_vga") << (boot ? "1\n" : "0\n");
		std::ofstream(dev / "drm" / node / "dev") << "226:" << minor << "\n";
		fs::create_symlink("../../../bus/" + bus, dev / "subsystem");
		fs::create_symlink("../../../bus/pci/drivers/" + driver,
			dev / "driver");
		fs::create_symlink("../..", dev / "drm" / node / "device");
		fs::create_symlink(dev / "drm" / node, dir / "sys/class/drm" / node);
	}

	fs::path dir;
	std::string sys;
};

// Runs a filter the way the kernel does.
unsigned
Verdict(const std::vector<sock_filter>& f, int nr, unsigned long cmd)
{
	struct seccomp_data data = {};
	data.nr = nr;
	data.args[1] = cmd;
	unsigned a = 0;
	for (size_t at = 0; at < f.size(); at++) {
		const sock_filter& i = f[at];
		switch (i.code) {
			case BPF_LD | BPF_W | BPF_ABS:
				a = *reinterpret_cast<const unsigned*>(
					reinterpret_cast<const char*>(&data) + i.k);
				break;
			case BPF_ALU | BPF_AND | BPF_K:
				a &= i.k;
				break;
			case BPF_JMP | BPF_JEQ | BPF_K:
				at += a == i.k ? i.jt : i.jf;
				break;
			case BPF_RET | BPF_K:
				return i.k;
			default:
				ADD_FAILURE() << "instruction " << i.code;
				return 0;
		}
	}
	ADD_FAILURE() << "the filter has no end";
	return 0;
}

}  // namespace

TEST(JailGpuGrant, OnlyIceweasel) {
	using kanso::jail::JailWantsGpu;
	EXPECT_TRUE(JailWantsGpu("iceweasel", "/usr/lib/iceweasel/iceweasel"));
	EXPECT_FALSE(JailWantsGpu("iceweasel", "/usr/bin/other"));
	EXPECT_FALSE(JailWantsGpu("mailhound", "/usr/lib/mailhound/mailhound"));
	EXPECT_FALSE(JailWantsGpu("vscode",
		"/usr/lib/kanso/vscode/kanso-vscode-window"));
}

TEST_F(JailGpu, TakesTheCardThePCStartedWith) {
	Card("0000:01:00.0", 128, "amdgpu", false);
	Card("0000:02:00.0", 129, "amdgpu", true);
	Gpu gpu;
	ASSERT_TRUE(kanso::jail::FindGpu(sys, &gpu));
	EXPECT_EQ(gpu.node, "renderD129");
	EXPECT_EQ(gpu.number, "226:129");
	EXPECT_EQ(gpu.device, "/sys/devices/pci0000:00/0000:02:00.0");
	EXPECT_EQ(gpu.driver, "amdgpu");
}

TEST_F(JailGpu, OrElseTheFirst) {
	Card("0000:02:00.0", 129, "amdgpu", false);
	Card("0000:01:00.0", 128, "amdgpu", false);
	Gpu gpu;
	ASSERT_TRUE(kanso::jail::FindGpu(sys, &gpu));
	EXPECT_EQ(gpu.node, "renderD128");
}

TEST_F(JailGpu, NoCardWithoutAFilterForItsDriver) {
	Card("0000:01:00.0", 128, "nouveau", true);
	Card("0000:02:00.0", 129, "amdgpu", false, "platform");
	fs::create_directories(dir / "sys/class/drm/card0");
	fs::create_directories(dir / "sys/class/drm/renderD");
	fs::create_directories(dir / "sys/class/drm/renderD12x");
	Gpu gpu;
	EXPECT_FALSE(kanso::jail::FindGpu(sys, &gpu));
	EXPECT_TRUE(gpu.node.empty());
	EXPECT_FALSE(kanso::jail::FindGpu(sys + "/none", &gpu));
}

TEST_F(JailGpu, TheJailSeesOnlyTheIdentityFiles) {
	Card("0000:01:00.0", 128, "amdgpu", true);
	Card("0000:02:00.0", 129, "amdgpu", false);
	Gpu gpu;
	ASSERT_TRUE(kanso::jail::FindGpu(sys, &gpu));
	fs::path root = dir / "jail";
	fs::create_directories(root / "sys");
	ASSERT_TRUE(kanso::jail::BuildGpuSys(root.string(), gpu));
	int files = 0;
	for (const auto& entry : fs::recursive_directory_iterator(root)) {
		if (entry.is_symlink() || !entry.is_regular_file())
			continue;
		files++;
		EXPECT_EQ(Text(entry.path()),
			entry.path().filename().string() + " of 0000:01:00.0\n");
	}
	EXPECT_EQ(files, 6);
	EXPECT_EQ(fs::read_symlink(root / "sys/dev/char/226:128"),
		"/sys/devices/pci0000:00/0000:01:00.0/drm/renderD128");
	EXPECT_FALSE(fs::exists(root / "sys/devices/pci0000:00/0000:02:00.0"));
}

TEST(JailGpuFilter, LetsMesaDrawAndNothingElse) {
	const auto f = kanso::jail::GpuFilter("amdgpu");
	ASSERT_FALSE(f.empty());
	const unsigned no = SECCOMP_RET_ERRNO | EACCES;
	// _IOWR('d', nr, size)
	auto drm = [&](unsigned nr) {
		return Verdict(f, SYS_ioctl, 0xc0206400ul | nr);
	};
	for (unsigned nr : {0x00u, 0x09u, 0x0cu, 0x2du, 0x2eu, 0xbfu, 0xc3u, 0xcdu,
			0x40u, 0x41u, 0x42u, 0x44u, 0x45u, 0x48u, 0x49u, 0x50u, 0x52u})
		EXPECT_EQ(drm(nr), SECCOMP_RET_ALLOW) << nr;
	// Global names, becoming master, display modes, leases.
	for (unsigned nr : {0x0au, 0x0bu, 0x1eu, 0xa2u, 0xaeu, 0xc6u, 0xffu})
		EXPECT_EQ(drm(nr), no) << nr;
	// USERPTR, VM, SCHED, and the room after them.
	for (unsigned nr : {0x51u, 0x53u, 0x55u, 0x56u, 0x9fu})
		EXPECT_EQ(drm(nr), no) << nr;
	EXPECT_EQ(Verdict(f, SYS_ioctl, 0x5401), SECCOMP_RET_ALLOW);   // TCGETS
	EXPECT_EQ(Verdict(f, SYS_openat, 0xc0206451), SECCOMP_RET_ALLOW);
	// The upper half of cmd, which the kernel ignores, changes nothing.
	EXPECT_EQ(Verdict(f, SYS_ioctl, 0x1c0206451ul), no);
}

TEST(JailGpuFilter, NoneForAnotherDriver) {
	EXPECT_TRUE(kanso::jail::GpuFilter("i915").empty());
	EXPECT_TRUE(kanso::jail::GpuFilter("").empty());
}
