#include "CaptureList.h"

#include "ServiceFd.h"
#include "UsbIds.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <string>
#include <vector>

#include <pthread.h>
#include <sys/socket.h>

namespace kanso {
namespace media {

namespace {

struct CapturePcm {
	int card = 0;
	int device = 0;
	std::string pcmName;
	std::string id;
	std::string name;
	std::string busId;
	bool cameraMic = false;
};

bool
read_line(const std::string& path, std::string* out)
{
	FILE* file = fopen(path.c_str(), "r");
	if (file == nullptr)
		return false;
	char buf[256];
	if (fgets(buf, sizeof(buf), file) == nullptr) {
		fclose(file);
		return false;
	}
	fclose(file);
	size_t n = strlen(buf);
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'
			|| buf[n - 1] == ' ' || buf[n - 1] == '\t'))
		n--;
	out->assign(buf, n);
	return !out->empty();
}

std::string
token(const std::string& raw)
{
	std::string out;
	for (size_t i = 0; i < raw.size() && out.size() < 32; i++) {
		unsigned char c = static_cast<unsigned char>(raw[i]);
		if (isalnum(c) || c == '-' || c == '_')
			out.push_back(static_cast<char>(c));
	}
	return out;
}

bool
parse_pcm(const std::string& line, CapturePcm* pcm, int* captureCount)
{
	std::vector<std::string> parts;
	size_t start = 0;
	while (start <= line.size()) {
		size_t found = line.find(" : ", start);
		if (found == std::string::npos) {
			parts.push_back(line.substr(start));
			break;
		}
		parts.push_back(line.substr(start, found - start));
		start = found + 3;
	}
	if (parts.size() < 2)
		return false;
	if (sscanf(parts[0].c_str(), "%d-%d", &pcm->card, &pcm->device) != 2)
		return false;
	pcm->pcmName = parts[1];
	*captureCount = 0;
	for (size_t i = 2; i < parts.size(); i++) {
		int count = 0;
		if (sscanf(parts[i].c_str(), "capture %d", &count) == 1)
			*captureCount = count;
	}
	return *captureCount > 0 && !pcm->pcmName.empty();
}

void
name_card(int card, std::vector<CapturePcm>* pcms)
{
	std::string cardId;
	char idPath[64];
	snprintf(idPath, sizeof(idPath), "/proc/asound/card%d/id", card);
	if (!read_line(idPath, &cardId))
		cardId.clear();
	cardId = token(cardId);
	char devPath[64];
	snprintf(devPath, sizeof(devPath), "/sys/class/sound/card%d/device", card);
	char* resolved = realpath(devPath, nullptr);
	uint32_t vendor = 0;
	uint32_t product = 0;
	std::string serial;
	std::string busId;
	bool cameraMic = false;
	bool usb = resolved != nullptr && kanso::camera::usb_identity_from(
		resolved, &vendor, &product, &serial, &busId, &cameraMic);
	if (resolved != nullptr)
		free(resolved);
	// Keep the flag off the stack slot realpath and snprintf just used.
	bool mic = cameraMic;
	std::string known;
	if (usb)
		known = kanso::camera::usb_device_name(vendor, product);
	int onCard = 0;
	for (const CapturePcm& pcm : *pcms) {
		if (pcm.card == card)
			onCard++;
	}
	for (CapturePcm& pcm : *pcms) {
		if (pcm.card != card)
			continue;
		if (usb && !busId.empty()) {
			pcm.busId = busId;
			pcm.cameraMic = mic;
			if (onCard == 1)
				pcm.id = busId;
			else {
				char suffix[16];
				snprintf(suffix, sizeof(suffix), "-pcm%d", pcm.device);
				pcm.id = busId + suffix;
			}
			if (!known.empty()) {
				pcm.name = known;
				if (mic)
					pcm.name += " mic";
			} else
				pcm.name = pcm.pcmName;
		} else {
			if (cardId.empty()) {
				char fallback[32];
				snprintf(fallback, sizeof(fallback), "card%d-pcm%d",
					pcm.card, pcm.device);
				pcm.id = fallback;
			} else {
				char id[64];
				snprintf(id, sizeof(id), "alsa-%s-%d", cardId.c_str(),
					pcm.device);
				pcm.id = id;
			}
			pcm.name = pcm.pcmName;
		}
	}
}

std::string
capture_list_text()
{
	std::vector<CapturePcm> pcms;
	FILE* file = fopen("/proc/asound/pcm", "r");
	if (file != nullptr) {
		char buf[256];
		while (fgets(buf, sizeof(buf), file) != nullptr) {
			size_t n = strlen(buf);
			while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
				n--;
			buf[n] = '\0';
			CapturePcm pcm;
			int captureCount = 0;
			if (!parse_pcm(buf, &pcm, &captureCount))
				continue;
			pcms.push_back(pcm);
		}
		fclose(file);
	}
	std::vector<int> cards;
	for (const CapturePcm& pcm : pcms) {
		bool seen = false;
		for (int card : cards) {
			if (card == pcm.card)
				seen = true;
		}
		if (!seen)
			cards.push_back(pcm.card);
	}
	for (int card : cards)
		name_card(card, &pcms);
	std::sort(pcms.begin(), pcms.end(),
		[](const CapturePcm& a, const CapturePcm& b) {
			return a.id < b.id;
		});
	std::string text;
	for (const CapturePcm& pcm : pcms) {
		if (pcm.id.empty() || pcm.name.empty())
			continue;
		text += "DEV ";
		text += pcm.id;
		text += " ";
		text += pcm.name;
		text += "\n";
	}
	text += "END\n";
	return text;
}

void
reply(int fd, const std::string& text)
{
	const char* data = text.c_str();
	size_t left = text.size();
	while (left > 0) {
		ssize_t n = send(fd, data, left, MSG_NOSIGNAL);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return;
		data += n;
		left -= static_cast<size_t>(n);
	}
}

void*
capture_list_thread(void*)
{
	int listenFd = service_listen_system("media_capture");
	if (listenFd < 0) {
		fprintf(stderr, "media_presenter: media_capture listen failed\n");
		return nullptr;
	}
	fprintf(stderr, "media_presenter: capture list listening\n");
	while (true) {
		int conn = accept(listenFd, nullptr, nullptr);
		if (conn < 0)
			continue;
		int pidfd = -1;
		if (service_peer_session(conn, &pidfd) != 0) {
			reply(conn, "ERR peer\n");
			close(conn);
			continue;
		}
		if (pidfd >= 0)
			close(pidfd);
		char buf[64];
		ssize_t n = recv(conn, buf, sizeof(buf) - 1, 0);
		if (n < 0)
			n = 0;
		buf[n] = '\0';
		while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
			buf[n - 1] = '\0';
			n--;
		}
		if (strcmp(buf, "LIST") == 0)
			reply(conn, capture_list_text());
		else
			reply(conn, "ERR list only\n");
		close(conn);
	}
	return nullptr;
}

}  // namespace

void
capture_list_start()
{
	pthread_t thread;
	pthread_create(&thread, nullptr, capture_list_thread, nullptr);
	pthread_detach(thread);
}

}  // namespace media
}  // namespace kanso
