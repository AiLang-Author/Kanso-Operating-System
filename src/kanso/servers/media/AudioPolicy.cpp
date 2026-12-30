// Session policy. PipeWire 0.3.81 is built with no session manager.
// The routing rule picks the default. Every other device stays available.
// This is not a BApplication. Do not run it on the host desktop.
#include <kanso/shared/KansoSessionPaths.h>
#include "AudioGraph.h"
#include "AudioRoute.h"

#include <alsa/asoundlib.h>

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr const char* kMarker = "# Written by kanso-audio-route.";

void
ensure_dir()
{
	mkdir(kanso_session::AudioDir().c_str(), 0700);
}

int
read_text(const char* path, char* out, size_t size)
{
	FILE* file = fopen(path, "r");
	if (file == NULL || size == 0)
		return -1;
	size_t n = fread(out, 1, size - 1, file);
	fclose(file);
	out[n] = '\0';
	return (int)n;
}

int
write_atomic(const char* path, const char* text)
{
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.kanso-new", path);
	FILE* file = fopen(tmp, "w");
	if (file == NULL)
		return -1;
	if (fputs(text, file) < 0) {
		fclose(file);
		unlink(tmp);
		return -1;
	}
	if (fclose(file) != 0 || rename(tmp, path) != 0) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

void
drop_old_asound()
{
	char first[80];
	FILE* file = fopen("/etc/asound.conf", "r");
	if (file == NULL)
		return;
	if (fgets(first, sizeof(first), file) == NULL)
		first[0] = '\0';
	fclose(file);
	if (strncmp(first, kMarker, strlen(kMarker)) == 0)
		unlink("/etc/asound.conf");
}

int
read_override(char* out, size_t size)
{
	out[0] = '\0';
	if (read_text(kanso_session::AudioFile("override").c_str(), out, size) < 0)
		return 0;
	out[strcspn(out, "\r\n")] = '\0';
	return out[0] != '\0' && strcmp(out, "-") != 0;
}

int
read_volume()
{
	char text[32];
	if (read_text(kanso_session::AudioFile("volume").c_str(), text, sizeof(text)) < 0) {
		write_atomic(kanso_session::AudioFile("volume").c_str(), "80\n");
		return 80;
	}
	int percent = atoi(text);
	if (percent < 0 || percent > 100)
		return 80;
	return percent;
}

void
push_control(kanso::media::RouteSnapshot* snap, int card, unsigned index,
	int on, const char* name)
{
	if (snap->controlCount >= kanso::media::kRouteMaxControls)
		return;
	kanso::media::RouteControl* ctl = &snap->controls[snap->controlCount];
	memset(ctl, 0, sizeof(*ctl));
	ctl->card = card;
	ctl->index = index;
	ctl->on = on;
	snprintf(ctl->name, sizeof(ctl->name), "%s", name);
	snap->controlCount++;
}

bool
wanted_control(const char* name)
{
	if (name == NULL)
		return false;
	if (strstr(name, " Jack") != NULL)
		return true;
	if (strcmp(name, "IEC958 Playback Switch") == 0)
		return true;
	return strstr(name, "Headphone") != NULL || strstr(name, "Line Out") != NULL
		|| strstr(name, "Speaker") != NULL;
}

void
read_card_ctls(kanso::media::RouteSnapshot* snap, int card)
{
	int before = snap->controlCount;
	char hw[16];
	snd_ctl_t* ctl = NULL;
	snprintf(hw, sizeof(hw), "hw:%d", card);
	if (snd_ctl_open(&ctl, hw, 0) < 0)
		return;
	snd_ctl_elem_list_t* list;
	snd_ctl_elem_list_alloca(&list);
	if (snd_ctl_elem_list(ctl, list) < 0) {
		snd_ctl_close(ctl);
		return;
	}
	int count = snd_ctl_elem_list_get_count(list);
	if (snd_ctl_elem_list_alloc_space(list, count) < 0
		|| snd_ctl_elem_list(ctl, list) < 0) {
		snd_ctl_close(ctl);
		return;
	}
	for (int i = 0; i < count; i++) {
		const char* name = snd_ctl_elem_list_get_name(list, i);
		if (!wanted_control(name))
			continue;
		snd_ctl_elem_id_t* id;
		snd_ctl_elem_value_t* value;
		snd_ctl_elem_id_alloca(&id);
		snd_ctl_elem_value_alloca(&value);
		snd_ctl_elem_list_get_id(list, i, id);
		snd_ctl_elem_value_set_id(value, id);
		int on = snd_ctl_elem_read(ctl, value) == 0
			&& snd_ctl_elem_value_get_boolean(value, 0);
		push_control(snap, card, snd_ctl_elem_id_get_index(id), on, name);
	}
	snd_ctl_elem_list_free_space(list);
	snd_ctl_close(ctl);
	if (snap->controlCount == before)
		push_control(snap, card, 0, 0, "Speaker");
}

void
read_eld_file(kanso::media::RouteSnapshot* snap, int card, int pcm,
	const char* path)
{
	if (snap->eldCount >= kanso::media::kRouteMaxEld)
		return;
	char text[2048];
	if (read_text(path, text, sizeof(text)) < 0)
		return;
	int present = 0;
	int valid = 0;
	int sad = -1;
	char name[kanso::media::kRouteName];
	name[0] = '\0';
	char* cursor = text;
	while (cursor != NULL && *cursor != '\0') {
		char* next = strchr(cursor, '\n');
		if (next != NULL)
			*next++ = '\0';
		int value = 0;
		char label[kanso::media::kRouteName];
		label[0] = '\0';
		if (sscanf(cursor, "monitor_name %95s", label) == 1)
			snprintf(name, sizeof(name), "%s", label);
		else if (sscanf(cursor, "monitor_present %d", &value) == 1)
			present = value;
		else if (sscanf(cursor, "eld_valid %d", &value) == 1)
			valid = value;
		else if (sscanf(cursor, "sad_count %d", &value) == 1)
			sad = value;
		cursor = next;
	}
	if (!present && !valid)
		return;
	kanso::media::RouteEld* eld = &snap->elds[snap->eldCount];
	memset(eld, 0, sizeof(*eld));
	eld->card = card;
	eld->pcm = pcm;
	eld->audio = (sad < 0) ? 1 : (sad > 0 ? 1 : 0);
	snprintf(eld->name, sizeof(eld->name), "%s", name);
	snap->eldCount++;
}

// A webcam mic shows up as a USB sound card. It is not a speaker.
// Counting it would move playback off HDMI.
bool
card_has_playback(const char* cardName)
{
	char path[256];
	snprintf(path, sizeof(path), "/proc/asound/%s", cardName);
	DIR* cardDir = opendir(path);
	if (cardDir == NULL)
		return false;
	bool playback = false;
	struct dirent* child;
	while ((child = readdir(cardDir)) != NULL) {
		const char* name = child->d_name;
		size_t len = strlen(name);
		if (strncmp(name, "pcm", 3) == 0 && len > 3 && name[len - 1] == 'p') {
			playback = true;
			break;
		}
	}
	closedir(cardDir);
	return playback;
}

// USB video class 0x0e on the same device means this sound card is a
// webcam. Those stay microphones even if the firmware also advertises
// a playback endpoint.
bool
card_is_webcam(const char* cardName)
{
	char link[256];
	snprintf(link, sizeof(link), "/sys/class/sound/%s/device", cardName);
	// realpath() wants PATH_MAX bytes. With less, the fortified call aborts.
	char iface[PATH_MAX];
	if (realpath(link, iface) == NULL)
		return false;
	char* slash = strrchr(iface, '/');
	if (slash == NULL || slash == iface)
		return false;
	*slash = '\0';
	DIR* dir = opendir(iface);
	if (dir == NULL)
		return false;
	bool video = false;
	struct dirent* ent;
	while ((ent = readdir(dir)) != NULL) {
		char clsPath[PATH_MAX + 300];
		snprintf(clsPath, sizeof(clsPath), "%s/%s/bInterfaceClass", iface,
			ent->d_name);
		FILE* file = fopen(clsPath, "r");
		if (file == NULL)
			continue;
		unsigned value = 0;
		int got = fscanf(file, "%x", &value);
		fclose(file);
		if (got == 1 && value == 0x0e) {
			video = true;
			break;
		}
	}
	closedir(dir);
	return video;
}

void
read_proc(kanso::media::RouteSnapshot* snap)
{
	DIR* dir = opendir("/proc/asound");
	if (dir == NULL)
		return;
	struct dirent* ent;
	while ((ent = readdir(dir)) != NULL) {
		if (strncmp(ent->d_name, "card", 4) != 0)
			continue;
		int card = atoi(ent->d_name + 4);
		char path[256];
		snprintf(path, sizeof(path), "/proc/asound/%s/usbid", ent->d_name);
		if (access(path, F_OK) == 0
			&& card_has_playback(ent->d_name)
			&& !card_is_webcam(ent->d_name)
			&& snap->usbCount < kanso::media::kRouteMaxUsb) {
			kanso::media::RouteUsb* usb = &snap->usbs[snap->usbCount];
			memset(usb, 0, sizeof(*usb));
			usb->card = card;
			char id[kanso::media::kRouteName];
			snprintf(path, sizeof(path), "/proc/asound/%s/id", ent->d_name);
			if (read_text(path, id, sizeof(id)) >= 0) {
				id[strcspn(id, "\r\n")] = '\0';
				snprintf(usb->name, sizeof(usb->name), "%s", id);
			}
			snap->usbCount++;
		}
		snprintf(path, sizeof(path), "/proc/asound/%s", ent->d_name);
		DIR* cardDir = opendir(path);
		if (cardDir == NULL)
			continue;
		struct dirent* child;
		while ((child = readdir(cardDir)) != NULL) {
			if (strncmp(child->d_name, "eld#", 4) != 0)
				continue;
			int device = 0;
			int pcm = 0;
			if (sscanf(child->d_name, "eld#%d.%d", &device, &pcm) < 2)
				continue;
			char eldPath[320];
			snprintf(eldPath, sizeof(eldPath), "%s/%s", path, child->d_name);
			read_eld_file(snap, card, pcm, eldPath);
		}
		closedir(cardDir);
	}
	closedir(dir);
}

// The speakers bluetooth_audio has ready: address, node and name.
void
read_bluetooth(kanso::media::RouteSnapshot* snap)
{
	char text[2048];
	if (read_text(kanso_session::RuntimeFile("kanso-bluetooth-outputs").c_str(),
			text, sizeof(text)) < 0)
		return;
	char* next = NULL;
	for (char* line = strtok_r(text, "\n", &next); line != NULL;
			line = strtok_r(NULL, "\n", &next)) {
		if (snap->bluetoothCount >= kanso::media::kRouteMaxBluetooth)
			return;
		kanso::media::RouteBluetooth* speaker
			= &snap->bluetooths[snap->bluetoothCount];
		if (sscanf(line, "%23[^\t]\t%*[^\t]\t%95[^\n]", speaker->address,
				speaker->name) == 2)
			snap->bluetoothCount++;
	}
}

void
read_hardware(kanso::media::RouteSnapshot* snap)
{
	memset(snap, 0, sizeof(*snap));
	int card = -1;
	while (snd_card_next(&card) == 0 && card >= 0)
		read_card_ctls(snap, card);
	read_proc(snap);
	read_bluetooth(snap);
}


void
apply_once(bool hardware)
{
	kanso::media::RouteSnapshot snap;
	memset(&snap, 0, sizeof(snap));
	const char* fixture = getenv("KANSO_AUDIO_FIXTURE");
	if (fixture != NULL && fixture[0] != '\0') {
		char text[65536];
		if (read_text(fixture, text, sizeof(text)) < 0)
			return;
		kanso::media::route_parse(text, &snap);
		hardware = false;
	} else if (hardware) {
		read_hardware(&snap);
	} else {
		return;
	}

	char overrideId[kanso::media::kRouteName];
	read_override(overrideId, sizeof(overrideId));
	kanso::media::RouteCatalog catalog;
	memset(&catalog, 0, sizeof(catalog));
	catalog.volume = read_volume();
	const char* saved = overrideId[0] != '\0' ? overrideId : NULL;
	kanso::media::route_choose(&snap, saved, &catalog);
	catalog.volume = read_volume();

	kanso::media::graph_apply(&catalog, hardware);
}

}  // namespace


int
main()
{
	signal(SIGPIPE, SIG_IGN);
	ensure_dir();
	drop_old_asound();
	for (;;) {
		apply_once(true);
		usleep(200000);
	}
	return 0;
}
