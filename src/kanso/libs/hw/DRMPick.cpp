#include "DRMPick.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <dirent.h>
#include <limits.h>
#include <stdlib.h>

namespace kanso {
namespace {

bool IsCardName(const char* name, int* index) {
	if (name == nullptr || std::strncmp(name, "card", 4) != 0)
		return false;
	const char* digits = name + 4;
	if (*digits < '0' || *digits > '9')
		return false;
	char* end = nullptr;
	long n = std::strtol(digits, &end, 10);
	if (end == digits || *end != '\0' || n < 0 || n > 31)
		return false;
	*index = static_cast<int>(n);
	return true;
}

bool StatusConnected(const char* text) {
	return text != nullptr && std::strncmp(text, "connected", 9) == 0
		&& (text[9] == '\0' || text[9] == '\n');
}

void CopyField(char* dst, size_t n, const char* src) {
	if (n == 0)
		return;
	if (src == nullptr)
		src = "";
	std::strncpy(dst, src, n - 1);
	dst[n - 1] = '\0';
}

const char* BaseName(const char* path) {
	if (path == nullptr || path[0] == '\0')
		return "";
	const char* slash = std::strrchr(path, '/');
	return slash != nullptr ? slash + 1 : path;
}

struct Card {
	int index;
	char driver[32];
	char device[PATH_MAX];
	bool connected;
	bool seen;
};

bool IsSimple(const Card& card) {
	return std::strcmp(card.driver, "simpledrm") == 0;
}

void ReadDriver(const char* drmDir, Card* card) {
	char path[PATH_MAX];
	std::snprintf(path, sizeof(path), "%s/card%d/device/driver", drmDir,
		card->index);
	char resolved[PATH_MAX];
	if (::realpath(path, resolved) == nullptr) {
		card->driver[0] = '\0';
		return;
	}
	CopyField(card->driver, sizeof(card->driver), BaseName(resolved));
}

void ReadDevice(const char* drmDir, Card* card) {
	char path[PATH_MAX];
	std::snprintf(path, sizeof(path), "%s/card%d/device", drmDir, card->index);
	if (::realpath(path, card->device) == nullptr)
		card->device[0] = '\0';
}

void ReadConnected(const char* drmDir, Card* card) {
	DIR* dir = ::opendir(drmDir);
	if (dir == nullptr)
		return;
	char prefix[16];
	std::snprintf(prefix, sizeof(prefix), "card%d-", card->index);
	size_t prefixLen = std::strlen(prefix);
	while (dirent* ent = ::readdir(dir)) {
		if (std::strncmp(ent->d_name, prefix, prefixLen) != 0)
			continue;
		char path[PATH_MAX];
		int nw = std::snprintf(path, sizeof(path), "%s/%s/status", drmDir,
			ent->d_name);
		if (nw < 0 || static_cast<size_t>(nw) >= sizeof(path))
			continue;
		FILE* f = std::fopen(path, "r");
		if (f == nullptr)
			continue;
		char text[64];
		text[0] = '\0';
		if (std::fgets(text, sizeof(text), f) == nullptr)
			text[0] = '\0';
		std::fclose(f);
		if (StatusConnected(text)) {
			card->connected = true;
			break;
		}
	}
	::closedir(dir);
}

}  // namespace

bool DRMCardConnected(const char* drmSysfsDir, int index) {
	if (drmSysfsDir == nullptr || index < 0 || index > 31)
		return false;
	Card card;
	std::memset(&card, 0, sizeof(card));
	card.index = index;
	ReadDriver(drmSysfsDir, &card);
	ReadConnected(drmSysfsDir, &card);
	return card.connected && !IsSimple(card);
}

int PickDRMCard(const char* drmSysfsDir, const char* fbDevicePath,
	DRMCardChoice* out) {
	if (drmSysfsDir == nullptr || drmSysfsDir[0] == '\0' || out == nullptr)
		return -EINVAL;

	DIR* dir = ::opendir(drmSysfsDir);
	if (dir == nullptr)
		return -errno;

	Card cards[32];
	std::memset(cards, 0, sizeof(cards));
	while (dirent* ent = ::readdir(dir)) {
		int index = 0;
		if (!IsCardName(ent->d_name, &index))
			continue;
		cards[index].seen = true;
		cards[index].index = index;
	}
	::closedir(dir);

	int found = 0;
	for (int i = 0; i < 32; i++) {
		if (!cards[i].seen)
			continue;
		found++;
		ReadDriver(drmSysfsDir, &cards[i]);
		ReadDevice(drmSysfsDir, &cards[i]);
		ReadConnected(drmSysfsDir, &cards[i]);
	}
	if (found == 0)
		return -ENOENT;

	char fbDevice[PATH_MAX];
	fbDevice[0] = '\0';
	if (fbDevicePath != nullptr && fbDevicePath[0] != '\0') {
		if (::realpath(fbDevicePath, fbDevice) == nullptr)
			fbDevice[0] = '\0';
	}

	int fbMatch = -1;
	int realConnected = -1;
	int anyConnected = -1;
	for (int i = 0; i < 32; i++) {
		if (!cards[i].seen)
			continue;
		if (fbMatch < 0 && fbDevice[0] != '\0' && cards[i].device[0] != '\0'
			&& std::strcmp(cards[i].device, fbDevice) == 0) {
			fbMatch = i;
		}
		if (!cards[i].connected)
			continue;
		if (anyConnected < 0)
			anyConnected = i;
		if (realConnected < 0 && !IsSimple(cards[i]))
			realConnected = i;
	}

	int chosen = -1;
	if (fbMatch >= 0 && !IsSimple(cards[fbMatch]))
		chosen = fbMatch;
	else if (realConnected >= 0)
		chosen = realConnected;
	else if (fbMatch >= 0)
		chosen = fbMatch;
	else if (anyConnected >= 0)
		chosen = anyConnected;
	else
		return -ENOENT;

	std::memset(out, 0, sizeof(*out));
	std::snprintf(out->path, sizeof(out->path), "/dev/dri/card%d", chosen);
	CopyField(out->driver, sizeof(out->driver), cards[chosen].driver);
	out->index = chosen;
	return 0;
}

}  // namespace kanso
