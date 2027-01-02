// The graphics card in a jail, for a browser's WebGL.
//
// A jail with this grant gets one render node (/dev/dri/renderD*), never a
// card node: a render node draws into its own buffers, and cannot set a
// display mode or open another program's buffer by its global name. Mesa
// looks the card up in /sys, so the jail also gets a made /sys that holds
// copies of that card's few identity files and nothing of the real one.
//
// The memory fence between programs is the card's own: the driver gives
// every open of the node its own GPU address space. What is left is the
// kernel driver's ioctls. GpuFilter lets through the ones Mesa draws with.
#ifndef KANSO_JAIL_GPU_H
#define KANSO_JAIL_GPU_H

#include <linux/filter.h>

#include <string>
#include <utility>
#include <vector>

namespace kanso::jail {

// An administrator's off switch: with this file no jail gets the card.
constexpr const char* kGpuOff = "/etc/kanso/jail-gpu-off";

struct Gpu {
	std::string node;    // "renderD128"
	std::string number;  // "226:128", its name in /sys/dev/char
	std::string device;  // "/sys/devices/pci0000:00/0000:01:00.0"
	std::string driver;  // "amdgpu"
	// name and text of the identity files
	std::vector<std::pair<std::string, std::string>> files;
};

// The catalog rows that get the card. The catalog has no column for it:
// Init writes the rows from its own schema (jail_builtin.h).
bool JailWantsGpu(const std::string& id, const std::string& binary);

// The render node of the card the PC started with, or else the first one.
// Only PCI cards with a driver GpuFilter knows. sys is "/sys" but in tests.
// False: no such card, and the jail starts without one.
bool FindGpu(const std::string& sys, Gpu* gpu);

// Makes the /sys copy below root, in an empty root + "/sys".
bool BuildGpuSys(const std::string& root, const Gpu& gpu);

// A seccomp program that refuses (EACCES) every DRM ioctl but the listed
// ones. Anything that is not a DRM ioctl passes, so it goes on top of the
// jail's own filter. Empty for a driver it does not know.
std::vector<sock_filter> GpuFilter(const std::string& driver);

}  // namespace kanso::jail

#endif  // KANSO_JAIL_GPU_H
