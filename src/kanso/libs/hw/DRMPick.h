#pragma once

namespace kanso {

// One DRM primary node. path is /dev/dri/cardN. driver is the last component
// of the device/driver symlink (amdgpu, bochs-drm, simpledrm, ...).
struct DRMCardChoice {
	char path[64];
	char driver[32];
	int index;
};

// Walk drmSysfsDir (/sys/class/drm). Ignore cardN-* and renderD*.
// Prefer the card whose device realpath equals fbDevicePath
// (/sys/class/graphics/fb0/device). A simpledrm card loses when another
// card has a connected output. If fb0 is absent, pick the first connected
// card under that same rule.
// Returns 0, or -ENOENT, or -errno.
int PickDRMCard(const char* drmSysfsDir, const char* fbDevicePath,
	DRMCardChoice* out);

// True when cardN exists, is not simpledrm and has a connected output.
bool DRMCardConnected(const char* drmSysfsDir, int index);

}
