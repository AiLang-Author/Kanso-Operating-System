// One PipeWire node per playback and capture device. The default follows
// the routing rule. Other nodes stay suspended until something opens them,
// so a DAW can take ice1712 (or any other card) without the desktop
// stealing it. Do not run this on the host: it opens the sound card.
#include <kanso/shared/KansoSessionPaths.h>
#include "AudioGraph.h"

#include <alsa/asoundlib.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace kanso {
namespace media {

namespace {

constexpr int kMaxPcm = 64;

struct PcmDev {
	int		card;
	int		device;
	int		stream;
	int		channels;
	int		known;
	int		digitalMic;
	char	format[12];
	char	node[64];
};

int
read_file(const char* path, char* out, size_t size)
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
node_name(char* out, size_t size, int stream, int card, int device)
{
	snprintf(out, size, "%s-%d-%d",
		stream == SND_PCM_STREAM_PLAYBACK ? "kanso-play" : "kanso-cap",
		card, device);
}

// format gets PipeWire's name for the sample format, or stays as it is for a
// line written before the format was kept.
int
cache_channels(int stream, int card, int device, char* format, size_t size)
{
	char text[8192];
	if (read_file(kanso_session::AudioFile("channels").c_str(), text, sizeof(text)) < 0)
		return 0;
	char* cursor = text;
	while (cursor != NULL && *cursor != '\0') {
		char* next = strchr(cursor, '\n');
		if (next != NULL)
			*next++ = '\0';
		char kind = 0;
		int c = 0;
		int d = 0;
		int ch = 0;
		char saved[12] = "";
		if (sscanf(cursor, "%c %d %d %d %11s", &kind, &c, &d, &ch, saved) >= 4) {
			int want = kind == 'c' ? SND_PCM_STREAM_CAPTURE
				: SND_PCM_STREAM_PLAYBACK;
			if (want == stream && c == card && d == device && ch > 0) {
				if (saved[0] != '\0')
					snprintf(format, size, "%s", saved);
				return ch;
			}
		}
		cursor = next;
	}
	return 0;
}

// The built-in microphones of newer laptops take 32 bits only, and some USB
// devices 24 bits only. ALSA's S24_LE is S24_32LE in PipeWire, and its S24_3LE
// is S24LE.
const char*
probe_format(snd_pcm_t* pcm, snd_pcm_hw_params_t* params)
{
	static const struct {
		snd_pcm_format_t	alsa;
		const char*			name;
	} kFormats[] = {
		{ SND_PCM_FORMAT_S16_LE, "S16LE" },
		{ SND_PCM_FORMAT_S32_LE, "S32LE" },
		{ SND_PCM_FORMAT_S24_LE, "S24_32LE" },
		{ SND_PCM_FORMAT_S24_3LE, "S24LE" },
	};
	for (const auto& format : kFormats) {
		if (snd_pcm_hw_params_test_format(pcm, params, format.alsa) == 0)
			return format.name;
	}
	return "S16LE";
}

int
probe_channels(int card, int device, int stream, char* format, size_t size)
{
	char hw[32];
	snprintf(hw, sizeof(hw), "hw:%d,%d", card, device);
	snd_pcm_t* pcm = NULL;
	int err = snd_pcm_open(&pcm, hw, (snd_pcm_stream_t)stream,
		SND_PCM_NONBLOCK);
	if (err == -EBUSY)
		return -1;
	if (err < 0)
		return 2;
	snd_pcm_hw_params_t* params;
	snd_pcm_hw_params_alloca(&params);
	unsigned int max = 2;
	if (snd_pcm_hw_params_any(pcm, params) >= 0) {
		snd_pcm_hw_params_get_channels_max(params, &max);
		snprintf(format, size, "%s", probe_format(pcm, params));
	}
	snd_pcm_close(pcm);
	if (max < 1)
		max = 1;
	if (max > 32)
		max = 32;
	return (int)max;
}

int
enumerate(PcmDev* devs, int maxDevs)
{
	int count = 0;
	int card = -1;
	while (snd_card_next(&card) == 0 && card >= 0) {
		char hw[16];
		snd_ctl_t* ctl = NULL;
		snprintf(hw, sizeof(hw), "hw:%d", card);
		if (snd_ctl_open(&ctl, hw, 0) < 0)
			continue;
		int device = -1;
		while (snd_ctl_pcm_next_device(ctl, &device) == 0 && device >= 0) {
			for (int stream = 0; stream < 2; stream++) {
				snd_pcm_info_t* info;
				snd_pcm_info_alloca(&info);
				snd_pcm_info_set_device(info, device);
				snd_pcm_info_set_subdevice(info, 0);
				snd_pcm_info_set_stream(info, (snd_pcm_stream_t)stream);
				if (snd_ctl_pcm_info(ctl, info) < 0)
					continue;
				if (count >= maxDevs)
					continue;
				PcmDev* dev = &devs[count];
				memset(dev, 0, sizeof(*dev));
				dev->card = card;
				dev->device = device;
				dev->stream = stream;
				node_name(dev->node, sizeof(dev->node), stream, card, device);
				dev->digitalMic = stream == SND_PCM_STREAM_CAPTURE
					&& strncmp(snd_pcm_info_get_id(info), "DMIC", 4) == 0;
				int cached = cache_channels(stream, card, device, dev->format,
					sizeof(dev->format));
				if (cached > 0 && dev->format[0] != '\0') {
					dev->channels = cached;
					dev->known = 1;
				} else {
					int probed = probe_channels(card, device, stream,
						dev->format, sizeof(dev->format));
					if (dev->format[0] == '\0')
						snprintf(dev->format, sizeof(dev->format), "S16LE");
					if (probed < 0) {
						dev->channels = cached > 0 ? cached : 2;
						dev->known = 0;
					} else {
						dev->channels = probed;
						dev->known = 1;
					}
				}
				count++;
			}
		}
		snd_ctl_close(ctl);
	}
	qsort(devs, (size_t)count, sizeof(PcmDev), [](const void* left,
		const void* right) {
		const PcmDev* a = static_cast<const PcmDev*>(left);
		const PcmDev* b = static_cast<const PcmDev*>(right);
		if (a->stream != b->stream)
			return a->stream - b->stream;
		if (a->card != b->card)
			return a->card - b->card;
		return a->device - b->device;
	});
	return count;
}

void
save_cache(const PcmDev* devs, int count)
{
	FILE* file = fopen(kanso_session::AudioFile("channels").c_str(), "w");
	if (file == NULL)
		return;
	for (int i = 0; i < count; i++) {
		if (!devs[i].known)
			continue;
		fprintf(file, "%c %d %d %d %s\n",
			devs[i].stream == SND_PCM_STREAM_CAPTURE ? 'c' : 'p',
			devs[i].card, devs[i].device, devs[i].channels, devs[i].format);
	}
	fclose(file);
}

int
channels_of(const PcmDev* devs, int count, int card, int device)
{
	for (int i = 0; i < count; i++) {
		if (devs[i].stream == SND_PCM_STREAM_PLAYBACK && devs[i].card == card
			&& devs[i].device == device)
			return devs[i].channels;
	}
	return 0;
}

void
append_port_suffix(char* name, size_t size, int channels)
{
	if (channels <= 2 || name == NULL)
		return;
	if (strstr(name, " ports)") != NULL)
		return;
	char extra[32];
	snprintf(extra, sizeof(extra), " (%d ports)", channels);
	size_t len = strlen(name);
	if (len + strlen(extra) + 1 >= size)
		return;
	memcpy(name + len, extra, strlen(extra) + 1);
}

bool
covers(const RouteCatalog* catalog, int card, int device)
{
	for (int i = 0; i < catalog->count; i++) {
		if (catalog->outputs[i].card == card
			&& catalog->outputs[i].device == device)
			return true;
	}
	return false;
}

void
add_uncovered(RouteCatalog* catalog, const PcmDev* devs, int count)
{
	for (int i = 0; i < count; i++) {
		if (devs[i].stream != SND_PCM_STREAM_PLAYBACK)
			continue;
		if (covers(catalog, devs[i].card, devs[i].device))
			continue;
		if (catalog->count >= kRouteMaxOutputs)
			return;
		RouteOutput* output = &catalog->outputs[catalog->count];
		memset(output, 0, sizeof(*output));
		snprintf(output->id, sizeof(output->id), "device:%d:%d",
			devs[i].card, devs[i].device);
		snprintf(output->name, sizeof(output->name), "Card %d device %d",
			devs[i].card, devs[i].device);
		append_port_suffix(output->name, sizeof(output->name),
			devs[i].channels);
		output->connected = 1;
		output->takesAudio = 1;
		output->card = devs[i].card;
		output->device = devs[i].device;
		output->hdmiSlot = -1;
		output->kind = kRouteBuiltin;
		catalog->count++;
	}
}

const char*
port_label(int index, char* scratch, size_t size)
{
	static const char* names[] = {
		"FL", "FR", "FC", "LFE", "RL", "RR", "SL", "SR"
	};
	if (index >= 0 && index < 8)
		return names[index];
	snprintf(scratch, size, "AUX%d", index - 8);
	return scratch;
}

void
ensure_volumes(const RouteCatalog* catalog)
{
	char text[16384];
	text[0] = '\0';
	read_file(kanso_session::AudioFile("volumes").c_str(), text, sizeof(text));
	bool changed = false;
	for (int i = 0; i < catalog->count; i++) {
		RouteVolume items[kRouteMaxOutputs];
		int n = route_read_volumes(text, items, kRouteMaxOutputs);
		bool found = false;
		for (int j = 0; j < n; j++) {
			if (strcmp(items[j].id, catalog->outputs[i].id) == 0)
				found = true;
		}
		if (found)
			continue;
		char next[16384];
		if (route_upsert_volume(text, catalog->outputs[i].id, 80, next,
			sizeof(next)) < 0)
			return;
		memcpy(text, next, sizeof(text));
		changed = true;
	}
	if (changed)
		write_atomic(kanso_session::AudioFile("volumes").c_str(), text);
}

int
percent_for(const RouteVolume* items, int count, const char* id)
{
	for (int i = 0; i < count; i++) {
		if (strcmp(items[i].id, id) == 0)
			return items[i].percent;
	}
	return 80;
}

void
write_integer(snd_ctl_t* ctl, snd_ctl_elem_id_t* id, int percent)
{
	snd_ctl_elem_info_t* info;
	snd_ctl_elem_value_t* value;
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&value);
	snd_ctl_elem_info_set_id(info, id);
	if (snd_ctl_elem_info(ctl, info) < 0
		|| snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_INTEGER)
		return;
	unsigned count = snd_ctl_elem_info_get_count(info);
	long lo = snd_ctl_elem_info_get_min(info);
	long hi = snd_ctl_elem_info_get_max(info);
	if (percent < 0)
		percent = 0;
	if (percent > 100)
		percent = 100;
	long want = lo + (hi - lo) * percent / 100;
	snd_ctl_elem_value_set_id(value, id);
	bool differ = true;
	if (snd_ctl_elem_read(ctl, value) == 0) {
		differ = false;
		for (unsigned i = 0; i < count; i++) {
			if (snd_ctl_elem_value_get_integer(value, i) != want)
				differ = true;
		}
	}
	if (!differ)
		return;
	for (unsigned i = 0; i < count; i++)
		snd_ctl_elem_value_set_integer(value, i, want);
	snd_ctl_elem_write(ctl, value);
}

void
write_switch_on(snd_ctl_t* ctl, snd_ctl_elem_id_t* id)
{
	snd_ctl_elem_info_t* info;
	snd_ctl_elem_value_t* value;
	snd_ctl_elem_info_alloca(&info);
	snd_ctl_elem_value_alloca(&value);
	snd_ctl_elem_info_set_id(info, id);
	if (snd_ctl_elem_info(ctl, info) < 0
		|| snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_BOOLEAN)
		return;
	unsigned count = snd_ctl_elem_info_get_count(info);
	snd_ctl_elem_value_set_id(value, id);
	bool need = true;
	if (snd_ctl_elem_read(ctl, value) == 0) {
		need = false;
		for (unsigned i = 0; i < count; i++) {
			if (!snd_ctl_elem_value_get_boolean(value, i))
				need = true;
		}
	}
	if (!need)
		return;
	for (unsigned i = 0; i < count; i++)
		snd_ctl_elem_value_set_boolean(value, i, 1);
	snd_ctl_elem_write(ctl, value);
}

int
name_percent(const RouteCatalog* catalog, const RouteVolume* items,
	int itemCount, int card, const char* needle)
{
	int percent = -1;
	for (int i = 0; i < catalog->count; i++) {
		const RouteOutput* output = &catalog->outputs[i];
		if (output->card != card)
			continue;
		if (strstr(output->id, needle) == NULL
			&& strstr(output->name, needle) == NULL)
			continue;
		int value = percent_for(items, itemCount, output->id);
		if (value > percent)
			percent = value;
	}
	return percent;
}

void
tune_card(int card, const RouteCatalog* catalog, const RouteVolume* items,
	int itemCount)
{
	int master = 0;
	bool any = false;
	for (int i = 0; i < catalog->count; i++) {
		if (catalog->outputs[i].card != card)
			continue;
		int value = percent_for(items, itemCount, catalog->outputs[i].id);
		if (!any || value > master)
			master = value;
		any = true;
	}
	if (!any)
		return;
	char hw[16];
	snd_ctl_t* ctl = NULL;
	snprintf(hw, sizeof(hw), "hw:%d", card);
	if (snd_ctl_open(&ctl, hw, 0) < 0)
		return;
	int headphone = name_percent(catalog, items, itemCount, card, "Headphone");
	int line = name_percent(catalog, items, itemCount, card, "Line Out");
	if (line < 0)
		line = name_percent(catalog, items, itemCount, card, "Line out");
	int speaker = name_percent(catalog, items, itemCount, card, "Speaker");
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
	static const char* wide[] = {
		"Master", "PCM", "Front", NULL
	};
	for (int i = 0; i < count; i++) {
		const char* name = snd_ctl_elem_list_get_name(list, i);
		snd_ctl_elem_id_t* id;
		snd_ctl_elem_id_alloca(&id);
		snd_ctl_elem_list_get_id(list, i, id);
		if (strcmp(name, "IEC958 Playback Switch") == 0) {
			int index = (int)snd_ctl_elem_id_get_index(id);
			for (int o = 0; o < catalog->count; o++) {
				if (catalog->outputs[o].card == card
					&& catalog->outputs[o].hdmiSlot == index)
					write_switch_on(ctl, id);
			}
			continue;
		}
		const char* which = NULL;
		int percent = master;
		if (strncmp(name, "Headphone ", 10) == 0 && headphone >= 0) {
			which = "Headphone";
			percent = headphone;
		} else if (strncmp(name, "Line Out ", 9) == 0 && line >= 0) {
			which = "Line Out";
			percent = line;
		} else if (strncmp(name, "Speaker ", 8) == 0 && speaker >= 0) {
			which = "Speaker";
			percent = speaker;
		} else {
			for (int w = 0; wide[w] != NULL; w++) {
				size_t len = strlen(wide[w]);
				if (strncmp(name, wide[w], len) == 0 && name[len] == ' ') {
					which = wide[w];
					break;
				}
			}
		}
		if (which == NULL)
			continue;
		const char* tail = strrchr(name, ' ');
		if (tail != NULL && strcmp(tail, " Volume") == 0)
			write_integer(ctl, id, percent);
		else if (tail != NULL && strcmp(tail, " Switch") == 0)
			write_switch_on(ctl, id);
	}
	snd_ctl_elem_list_free_space(list);
	snd_ctl_close(ctl);
}

void
apply_volumes(const RouteCatalog* catalog)
{
	char text[16384];
	text[0] = '\0';
	read_file(kanso_session::AudioFile("volumes").c_str(), text, sizeof(text));
	RouteVolume items[kRouteMaxOutputs];
	int itemCount = route_read_volumes(text, items, kRouteMaxOutputs);
	if (itemCount < 0)
		itemCount = 0;
	int seen[32];
	int seenCount = 0;
	for (int i = 0; i < catalog->count; i++) {
		int card = catalog->outputs[i].card;
		// bluetooth_audio sets the level of its own outputs.
		bool have = card < 0;
		for (int s = 0; s < seenCount; s++) {
			if (seen[s] == card)
				have = true;
		}
		if (have || seenCount >= 32)
			continue;
		seen[seenCount++] = card;
		tune_card(card, catalog, items, itemCount);
	}
}

const char*
position_name(int index)
{
	static const char* names[] = {
		"FL", "FR", "FC", "LFE", "RL", "RR", "SL", "SR"
	};
	if (index >= 0 && index < 8)
		return names[index];
	return NULL;
}

void
write_position(FILE* file, int channels)
{
	fputs("            audio.position = [", file);
	for (int i = 0; i < channels; i++) {
		if (i > 0)
			fputc(' ', file);
		const char* name = position_name(i);
		if (name != NULL)
			fputs(name, file);
		else
			fprintf(file, "AUX%d", i - 8);
	}
	fputs(" ]\n", file);
}

void
write_node(FILE* file, const PcmDev* dev)
{
	int channels = dev->channels > 0 ? dev->channels : 2;
	const char* factory = dev->stream == SND_PCM_STREAM_PLAYBACK
		? "api.alsa.pcm.sink" : "api.alsa.pcm.source";
	const char* mediaClass = dev->stream == SND_PCM_STREAM_PLAYBACK
		? "Audio/Sink" : "Audio/Source";
	fprintf(file,
		"    { factory = adapter\n"
		"        args = {\n"
		"            factory.name = %s\n"
		"            node.name = \"%s\"\n"
		"            node.description = \"Card %d device %d\"\n"
		"            media.class = \"%s\"\n"
		"            node.suspend-on-idle = true\n",
		factory, dev->node, dev->card, dev->device, mediaClass);
	write_position(file, channels);
	// Without this the adapter stays at 0 ports, so nothing can link.
	fputs(
		"            adapter.auto-port-config = {\n"
		"                mode = dsp\n"
		"                monitor = false\n"
		"                control = false\n"
		"                position = preserve\n"
		"            }\n",
		file);
	fprintf(file,
		"            api.alsa.path = \"hw:%d,%d\"\n"
		"            api.alsa.period-size = 256\n"
		"            api.alsa.headroom = 512\n"
		"            audio.format = %s\n"
		"            audio.rate = 48000\n"
		"            audio.channels = %d\n"
		"        }\n"
		"    }\n",
		dev->card, dev->device, dev->format[0] != '\0' ? dev->format : "S16LE",
		channels);
}

int
write_conf(const PcmDev* devs, int count)
{
	std::string conf = kanso_session::RuntimeFile("kanso-pipewire.conf");
	const char* path = conf.c_str();
	char tmp[128];
	snprintf(tmp, sizeof(tmp), "%s.kanso-new", path);
	FILE* file = fopen(tmp, "w");
	if (file == NULL)
		return -1;
	fputs(
		"context.properties = {\n"
		"    core.daemon = true\n"
		"    core.name = pipewire-0\n"
		"    default.clock.rate = 48000\n"
		"    default.clock.quantum = 256\n"
		"    default.clock.min-quantum = 256\n"
		"    default.clock.max-quantum = 256\n"
		"}\n"
		"\n"
		"context.spa-libs = {\n"
		"    audio.convert.* = audioconvert/libspa-audioconvert\n"
		"    support.* = support/libspa-support\n"
		"    api.alsa.* = alsa/libspa-alsa\n"
		"}\n"
		"\n"
		"context.modules = [\n"
		"    { name = libpipewire-module-protocol-native }\n"
		"    { name = libpipewire-module-metadata }\n"
		"    { name = libpipewire-module-adapter }\n"
		"    { name = libpipewire-module-client-node }\n"
		"    { name = libpipewire-module-link-factory }\n"
		"    { name = libpipewire-module-access }\n"
		"    { name = libpipewire-module-rt\n"
		"        flags = [ ifexists nofail ]\n"
		"        args = { rt.prio = 20 nice.level = -11 }\n"
		"    }\n"
		"]\n"
		"\n"
		"context.objects = [\n",
		file);
	for (int i = 0; i < count; i++)
		write_node(file, &devs[i]);
	fputs("]\n", file);
	if (fclose(file) != 0 || rename(tmp, path) != 0) {
		unlink(tmp);
		return -1;
	}
	return 0;
}

void
build_set_id(const PcmDev* devs, int count, char* out, size_t size)
{
	size_t used = 0;
	if (size == 0)
		return;
	out[0] = '\0';
	for (int i = 0; i < count; i++) {
		int wrote = snprintf(out + used, size - used, "%s%d:%d:%d:%s,",
			devs[i].stream == SND_PCM_STREAM_CAPTURE ? "c" : "p",
			devs[i].card, devs[i].device, devs[i].channels, devs[i].format);
		if (wrote < 0 || used + (size_t)wrote >= size) {
			out[size - 1] = '\0';
			return;
		}
		used += (size_t)wrote;
	}
}

// Returns how many PipeWire daemons took the signal. kill() refuses another
// account's daemon, so only this session's PipeWire counts.
int
kill_pipewire()
{
	int signalled = 0;
	DIR* dir = opendir("/proc");
	if (dir == NULL)
		return 0;
	struct dirent* ent;
	while ((ent = readdir(dir)) != NULL) {
		if (ent->d_name[0] < '1' || ent->d_name[0] > '9')
			continue;
		char path[64];
		char comm[32];
		snprintf(path, sizeof(path), "/proc/%s/comm", ent->d_name);
		if (read_file(path, comm, sizeof(comm)) < 0)
			continue;
		comm[strcspn(comm, "\r\n")] = '\0';
		if (strcmp(comm, "pipewire") == 0 && kill(atoi(ent->d_name), SIGTERM) == 0)
			signalled++;
	}
	closedir(dir);
	return signalled;
}

void
maybe_restart(const PcmDev* devs, int count)
{
	char id[4096];
	build_set_id(devs, count, id, sizeof(id));
	char wanted[4200];
	snprintf(wanted, sizeof(wanted), "%s\n", id);
	write_atomic(kanso_session::RuntimeFile("kanso-pipewire.wanted").c_str(), wanted);
	static char armed[4096];
	char current[4096];
	current[0] = '\0';
	if (read_file(kanso_session::RuntimeFile("kanso-pipewire.set").c_str(), current, sizeof(current))
		>= 0)
		current[strcspn(current, "\r\n")] = '\0';
	if (strcmp(current, id) == 0) {
		armed[0] = '\0';
		return;
	}
	if (armed[0] != '\0' && strcmp(armed, id) == 0)
		return;
	// Arm only when a daemon took the signal. At session start the policy
	// can run before kanso-svc has started PipeWire; the next pass retries.
	if (kill_pipewire() > 0)
		snprintf(armed, sizeof(armed), "%s", id);
}

// pw-link blocks forever when the daemon accepts the client and never
// answers. Two seconds is enough for a live reply. A stuck child is killed.
int
wait_for(pid_t pid)
{
	for (int i = 0; i < 40; i++) {
		int status = 0;
		pid_t got = waitpid(pid, &status, WNOHANG);
		if (got == pid)
			return status;
		if (got < 0)
			return -1;
		usleep(50000);
	}
	kill(pid, SIGKILL);
	int status = 0;
	waitpid(pid, &status, 0);
	return -1;
}

int
run_argv(char* const argv[])
{
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		execv(argv[0], argv);
		_exit(127);
	}
	return wait_for(pid);
}

void
set_metadata(const char* key, const char* name)
{
	if (access("/usr/bin/pw-metadata", X_OK) != 0 || name == NULL
		|| name[0] == '\0')
		return;
	char value[160];
	snprintf(value, sizeof(value), "{ \"name\": \"%s\" }", name);
	char* argv[] = {
		(char*)"/usr/bin/pw-metadata", (char*)"0", (char*)key, value, NULL
	};
	run_argv(argv);
}

// Ports are kept as "ID node:port", as "pw-link -I" lists them. Two streams of
// one program have the same name, so only the ID tells them apart.
const char*
port_name(const char* port)
{
	port += strspn(port, " \t");
	port += strspn(port, "0123456789");
	return port + strspn(port, " \t");
}

void
port_node(const char* port, char* node, size_t size)
{
	port = port_name(port);
	const char* colon = strrchr(port, ':');
	if (colon == NULL || colon == port || size == 0) {
		if (size > 0)
			node[0] = '\0';
		return;
	}
	size_t len = (size_t)(colon - port);
	if (len >= size)
		len = size - 1;
	memcpy(node, port, len);
	node[len] = '\0';
}

const char*
channel_suffix(const char* port)
{
	const char* colon = strrchr(port, ':');
	const char* name = colon != NULL ? colon + 1 : port;
	const char* mark = strrchr(name, '_');
	if (mark == NULL || mark[1] == '\0')
		return NULL;
	return mark + 1;
}

struct Link {
	char	out[160];
	char	in[160];
};

int
parse_links(const char* text, Link* links, int maxLinks)
{
	int count = 0;
	char current[160];
	current[0] = '\0';
	const char* cursor = text;
	while (cursor != NULL && *cursor != '\0' && count < maxLinks) {
		char line[180];
		size_t n = 0;
		while (cursor[n] != '\0' && cursor[n] != '\n' && n + 1 < sizeof(line))
			n++;
		memcpy(line, cursor, n);
		line[n] = '\0';
		cursor += n;
		if (*cursor == '\n')
			cursor++;
		char* arrow = strstr(line, " -> ");
		if (arrow != NULL) {
			*arrow = '\0';
			snprintf(links[count].out, sizeof(links[count].out), "%s", line);
			snprintf(links[count].in, sizeof(links[count].in), "%s",
				arrow + 4);
			count++;
			continue;
		}
		char* via = strstr(line, "|->");
		if (via != NULL && current[0] != '\0') {
			char* input = via + 3;
			while (*input == ' ')
				input++;
			snprintf(links[count].out, sizeof(links[count].out), "%s",
				current);
			snprintf(links[count].in, sizeof(links[count].in), "%s", input);
			count++;
			continue;
		}
		char* start = line;
		while (*start == ' ' || *start == '\t')
			start++;
		if (*start != '\0')
			snprintf(current, sizeof(current), "%s", start);
	}
	return count;
}

bool
find_node_port(const char* ports, const char* wanted, const char* suffix,
	char* out, size_t size)
{
	const char* cursor = ports;
	while (cursor != NULL && *cursor != '\0') {
		char line[180];
		size_t n = 0;
		while (cursor[n] != '\0' && cursor[n] != '\n' && n + 1 < sizeof(line))
			n++;
		memcpy(line, cursor, n);
		line[n] = '\0';
		cursor += n;
		if (*cursor == '\n')
			cursor++;
		if (strstr(line, "monitor") != NULL)
			continue;
		char node[96];
		port_node(line, node, sizeof(node));
		const char* got = channel_suffix(line);
		if (strcmp(node, wanted) == 0 && got != NULL && strcmp(got, suffix) == 0) {
			snprintf(out, size, "%s", line + strspn(line, " \t"));
			return true;
		}
	}
	return false;
}

void
port_id(const char* port, char* id, size_t size)
{
	snprintf(id, size, "%.*s", (int)strspn(port, "0123456789"), port);
}

void
pw_unlink(const char* out, const char* in)
{
	char outId[16];
	char inId[16];
	port_id(out, outId, sizeof(outId));
	port_id(in, inId, sizeof(inId));
	char* argv[] = {
		(char*)"/usr/bin/pw-link", (char*)"-d", outId, inId, NULL
	};
	run_argv(argv);
}

void
pw_link_ports(const char* out, const char* in)
{
	char outId[16];
	char inId[16];
	port_id(out, outId, sizeof(outId));
	port_id(in, inId, sizeof(inId));
	char* argv[] = {
		(char*)"/usr/bin/pw-link", outId, inId, NULL
	};
	run_argv(argv);
}

char*
read_pipe(const char* command)
{
	int fds[2];
	if (pipe(fds) != 0)
		return NULL;
	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return NULL;
	}
	if (pid == 0) {
		if (dup2(fds[1], STDOUT_FILENO) < 0)
			_exit(127);
		close(fds[0]);
		close(fds[1]);
		execl("/bin/sh", "sh", "-c", command, (char*)NULL);
		_exit(127);
	}
	close(fds[1]);
	if (fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0) {
		close(fds[0]);
		kill(pid, SIGKILL);
		wait_for(pid);
		return NULL;
	}
	size_t cap = 65536;
	char* text = static_cast<char*>(malloc(cap));
	if (text == NULL) {
		close(fds[0]);
		kill(pid, SIGKILL);
		wait_for(pid);
		return NULL;
	}
	size_t n = 0;
	for (int i = 0; i < 40 && n + 1 < cap; i++) {
		ssize_t got = read(fds[0], text + n, cap - 1 - n);
		if (got > 0) {
			n += (size_t)got;
			continue;
		}
		if (got == 0)
			break;
		if (errno != EAGAIN && errno != EWOULDBLOCK)
			break;
		int status = 0;
		if (waitpid(pid, &status, WNOHANG) == pid) {
			pid = -1;
			for (;;) {
				got = read(fds[0], text + n, cap - 1 - n);
				if (got <= 0)
					break;
				n += (size_t)got;
				if (n + 1 >= cap)
					break;
			}
			break;
		}
		usleep(50000);
	}
	text[n] = '\0';
	close(fds[0]);
	if (pid > 0) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
	}
	return text;
}

// A mono stream has one port, which plays on both front speakers. ALSA programs
// wait without a time limit for the first link, so an unlinked one hangs.
void
follow_mono(const char* port, const char* sinkNode, const char* previous,
	const Link* links, int linkCount, const char* inputs)
{
	char targets[2][160];
	bool found[2];
	bool onTarget[2] = { false, false };
	found[0] = find_node_port(inputs, sinkNode, "FL", targets[0],
		sizeof(targets[0]));
	found[1] = find_node_port(inputs, sinkNode, "FR", targets[1],
		sizeof(targets[1]));
	if (!found[0] && !found[1])
		return;
	for (int i = 0; i < linkCount; i++) {
		if (strcmp(links[i].out, port) != 0)
			continue;
		bool known = false;
		for (int side = 0; side < 2; side++) {
			if (found[side] && strcmp(links[i].in, targets[side]) == 0)
				known = onTarget[side] = true;
		}
		if (known)
			continue;
		char node[96];
		port_node(links[i].in, node, sizeof(node));
		// Someone linked it elsewhere by hand: leave it alone.
		if (previous[0] == '\0' || strcmp(node, previous) != 0)
			return;
	}
	for (int i = 0; i < linkCount; i++) {
		if (strcmp(links[i].out, port) != 0)
			continue;
		if ((!found[0] || strcmp(links[i].in, targets[0]) != 0)
			&& (!found[1] || strcmp(links[i].in, targets[1]) != 0))
			pw_unlink(port, links[i].in);
	}
	for (int side = 0; side < 2; side++) {
		if (found[side] && !onTarget[side])
			pw_link_ports(port, targets[side]);
	}
}

void
follow_port(const char* port, const char* sinkNode, const char* previous,
	const Link* links, int linkCount, const char* inputs)
{
	if (strstr(port, "monitor") != NULL)
		return;
	const char* name = port_name(port);
	if (strncmp(name, "kanso-cap-", 10) == 0
		|| strncmp(name, "alsa_capture.", 13) == 0)
		return;
	bool mix = strncmp(name, "kanso-playback:", 15) == 0;
	const char* suffix = channel_suffix(port);
	if (suffix == NULL)
		return;
	if (mix && strcmp(suffix, "FL") != 0 && strcmp(suffix, "FR") != 0)
		return;
	if (!mix && strcmp(suffix, "MONO") == 0) {
		follow_mono(port, sinkNode, previous, links, linkCount, inputs);
		return;
	}
	char target[160];
	if (!find_node_port(inputs, sinkNode, suffix, target, sizeof(target)))
		return;
	bool onTarget = false;
	bool foreign = false;
	for (int i = 0; i < linkCount; i++) {
		if (strcmp(links[i].out, port) != 0)
			continue;
		if (strcmp(links[i].in, target) == 0) {
			onTarget = true;
			continue;
		}
		char node[96];
		port_node(links[i].in, node, sizeof(node));
		if (previous[0] != '\0' && strcmp(node, previous) == 0)
			continue;
		foreign = true;
	}
	if (!mix && foreign)
		return;
	for (int i = 0; i < linkCount; i++) {
		if (strcmp(links[i].out, port) != 0)
			continue;
		if (strcmp(links[i].in, target) != 0)
			pw_unlink(port, links[i].in);
	}
	if (!onTarget)
		pw_link_ports(port, target);
}

// A program that records through ALSA waits, without a time limit, until its
// stream is linked. OpenAL holds its global lock during that wait, so an
// unlinked microphone freezes the whole program. A stream that already has a
// link keeps it: the user may have picked that input by hand.
void
follow_capture(const char* port, const char* sourceNode, const Link* links,
	int linkCount, const char* outputs)
{
	if (strncmp(port_name(port), "alsa_capture.", 13) != 0)
		return;
	const char* suffix = channel_suffix(port);
	if (suffix == NULL)
		return;
	for (int i = 0; i < linkCount; i++) {
		if (strcmp(links[i].in, port) == 0)
			return;
	}
	char source[160];
	if (!find_node_port(outputs, sourceNode, suffix, source, sizeof(source))) {
		// A mono stream, or a stereo stream on a mono microphone.
		if (strcmp(suffix, "MONO") != 0 && strcmp(suffix, "FR") != 0)
			return;
		if (!find_node_port(outputs, sourceNode, "FL", source, sizeof(source)))
			return;
	}
	pw_link_ports(source, port);
}

// Either node may be NULL or empty when the machine has no such device.
void
link_default(const char* sinkNode, const char* sourceNode)
{
	bool haveSink = sinkNode != NULL && sinkNode[0] != '\0';
	bool haveSource = sourceNode != NULL && sourceNode[0] != '\0';
	if (!haveSink && !haveSource)
		return;
	if (access("/usr/bin/pw-link", X_OK) != 0)
		return;
	char previous[96];
	previous[0] = '\0';
	if (read_file(kanso_session::RuntimeFile("kanso-default.sink").c_str(), previous, sizeof(previous))
		>= 0)
		previous[strcspn(previous, "\r\n")] = '\0';
	char* outputs = read_pipe("/usr/bin/pw-link -I -o");
	char* inputs = read_pipe("/usr/bin/pw-link -I -i");
	char* linked = read_pipe("/usr/bin/pw-link -I -l");
	if (outputs == NULL || inputs == NULL) {
		free(outputs);
		free(inputs);
		free(linked);
		return;
	}
	Link links[512];
	int linkCount = 0;
	if (linked != NULL)
		linkCount = parse_links(linked, links, 512);
	// This pass must leave both lists whole. The playback pass cuts outputs.
	for (const char* line = inputs; haveSource && *line != '\0';) {
		line += strspn(line, " \t");
		size_t n = strcspn(line, "\n");
		char port[180];
		if (n > 0 && n < sizeof(port)) {
			memcpy(port, line, n);
			port[n] = '\0';
			follow_capture(port, sourceNode, links, linkCount, outputs);
		}
		line += n;
		if (*line == '\n')
			line++;
	}
	if (haveSink) {
		char* cursor = outputs;
		while (cursor != NULL && *cursor != '\0') {
			char* next = strchr(cursor, '\n');
			if (next != NULL)
				*next++ = '\0';
			cursor += strspn(cursor, " \t");
			if (cursor[0] != '\0') {
				follow_port(cursor, sinkNode, previous, links, linkCount,
					inputs);
			}
			cursor = next;
		}
		char stored[128];
		snprintf(stored, sizeof(stored), "%s\n", sinkNode);
		write_atomic(kanso_session::RuntimeFile("kanso-default.sink").c_str(),
			stored);
	}
	free(outputs);
	free(inputs);
	free(linked);
}

void
write_catalog_file(const RouteCatalog* catalog, const PcmDev* devs, int count)
{
	char* text = static_cast<char*>(malloc(131072));
	if (text == NULL)
		return;
	int wrote = route_write_catalog(catalog, text, 131072);
	if (wrote < 0) {
		free(text);
		return;
	}
	size_t used = (size_t)wrote;
	for (int i = 0; i < catalog->count && used + 64 < 131072; i++) {
		int channels = channels_of(devs, count, catalog->outputs[i].card,
			catalog->outputs[i].device);
		if (channels <= 0)
			channels = 2;
		for (int p = 0; p < channels && used + 80 < 131072; p++) {
			char scratch[16];
			const char* label = port_label(p, scratch, sizeof(scratch));
			int next = snprintf(text + used, 131072 - used,
				"port\t%s\t%d\t%s\n", catalog->outputs[i].id, p, label);
			if (next < 0 || used + (size_t)next >= 131072)
				break;
			used += (size_t)next;
		}
	}
	for (int i = 0; i < count && used + 80 < 131072; i++) {
		if (devs[i].stream != SND_PCM_STREAM_CAPTURE)
			continue;
		int next = snprintf(text + used, 131072 - used,
			"input\tcap:%d:%d\t%d\t%d\t%d\tCapture %d:%d\n",
			devs[i].card, devs[i].device, devs[i].card, devs[i].device,
			devs[i].channels, devs[i].card, devs[i].device);
		if (next < 0 || used + (size_t)next >= 131072)
			break;
		used += (size_t)next;
	}
	write_atomic(kanso_session::AudioFile("outputs").c_str(), text);
	free(text);
}

void
write_devices_file(const PcmDev* devs, int count)
{
	char* text = static_cast<char*>(malloc(8192));
	if (text == NULL)
		return;
	size_t used = 0;
	text[0] = '\0';
	for (int i = 0; i < count && used + 80 < 8192; i++) {
		int next = snprintf(text + used, 8192 - used, "%s %d %d %d %s\n",
			devs[i].stream == SND_PCM_STREAM_CAPTURE ? "cap" : "play",
			devs[i].card, devs[i].device, devs[i].channels, devs[i].node);
		if (next < 0)
			break;
		used += (size_t)next;
	}
	write_atomic(kanso_session::AudioFile("devices").c_str(), text);
	free(text);
}

bool
card_is_usb(int card)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/asound/card%d/usbid", card);
	return access(path, F_OK) == 0;
}

bool
mic_plugged_in(int card)
{
	char hw[16];
	snd_ctl_t* ctl = NULL;
	snprintf(hw, sizeof(hw), "hw:%d", card);
	if (snd_ctl_open(&ctl, hw, 0) < 0)
		return false;
	bool plugged = false;
	snd_ctl_elem_list_t* list;
	snd_ctl_elem_list_alloca(&list);
	if (snd_ctl_elem_list(ctl, list) == 0
		&& snd_ctl_elem_list_alloc_space(list,
			snd_ctl_elem_list_get_count(list)) == 0) {
		int count = snd_ctl_elem_list(ctl, list) == 0
			? (int)snd_ctl_elem_list_get_used(list) : 0;
		for (int i = 0; i < count && !plugged; i++) {
			const char* name = snd_ctl_elem_list_get_name(list, i);
			if (strstr(name, "Mic") == NULL || strstr(name, " Jack") == NULL
				|| strstr(name, "Phantom") != NULL)
				continue;
			snd_ctl_elem_id_t* id;
			snd_ctl_elem_value_t* value;
			snd_ctl_elem_id_alloca(&id);
			snd_ctl_elem_value_alloca(&value);
			snd_ctl_elem_list_get_id(list, i, id);
			snd_ctl_elem_value_set_id(value, id);
			plugged = snd_ctl_elem_read(ctl, value) == 0
				&& snd_ctl_elem_value_get_boolean(value, 0);
		}
		snd_ctl_elem_list_free_space(list);
	}
	snd_ctl_close(ctl);
	return plugged;
}

// A laptop's built-in microphones are a device of their own next to the
// microphone socket. They are in use until something is plugged in there.
const PcmDev*
prefer_digital_mic(const PcmDev* source, const PcmDev* devs, int count)
{
	if (source == NULL || source->digitalMic)
		return source;
	for (int i = 0; i < count; i++) {
		if (devs[i].digitalMic && devs[i].card == source->card)
			return mic_plugged_in(source->card) ? source : &devs[i];
	}
	return source;
}

// A headset's own microphone goes with its speakers. Next comes a card that
// can only record, such as a webcam: someone plugged it in to use it. The
// inputs on the main sound card are last, since often nothing is plugged in.
const PcmDev*
capture_for(const RouteCatalog* catalog, const PcmDev* devs, int count)
{
	const PcmDev* first = NULL;
	const PcmDev* sameCard = NULL;
	const PcmDev* recordOnly = NULL;
	for (int i = 0; i < count; i++) {
		if (devs[i].stream != SND_PCM_STREAM_CAPTURE)
			continue;
		if (first == NULL)
			first = &devs[i];
		if (sameCard == NULL && catalog->choice.card >= 0
			&& devs[i].card == catalog->choice.card)
			sameCard = &devs[i];
		bool plays = false;
		for (int j = 0; j < count; j++) {
			if (devs[j].stream == SND_PCM_STREAM_PLAYBACK
				&& devs[j].card == devs[i].card)
				plays = true;
		}
		if (recordOnly == NULL && !plays)
			recordOnly = &devs[i];
	}
	if (sameCard != NULL && card_is_usb(sameCard->card))
		return sameCard;
	if (recordOnly != NULL)
		return recordOnly;
	return prefer_digital_mic(sameCard != NULL ? sameCard : first, devs, count);
}

// PipeWire 0.3.81 can start a card before any sound is queued when a playing
// stream moves to it (snd_pcm_start: Broken pipe), and the card then stays
// silent. A fresh daemon starts it properly. Only a pick in Media preferences,
// or going back to automatic, takes this path.
void
restart_for_pick(const RouteCatalog* catalog)
{
	static bool seen = false;
	static bool manual = false;
	static int card = -1;
	static int device = -1;
	const RouteChoice& now = catalog->choice;
	bool picked = now.automatic == 0;
	if (seen && (picked || manual) && now.card >= 0
		&& (now.card != card || now.device != device))
		kill_pipewire();
	seen = true;
	manual = picked;
	card = now.card;
	device = now.device;
}

}  // namespace

void
graph_apply(RouteCatalog* catalog, bool hardware)
{
	if (catalog == NULL)
		return;
	mkdir(kanso_session::AudioDir().c_str(), 0700);
	PcmDev devs[kMaxPcm];
	int count = 0;
	if (hardware)
		count = enumerate(devs, kMaxPcm);
	for (int i = 0; i < catalog->count; i++) {
		int channels = channels_of(devs, count, catalog->outputs[i].card,
			catalog->outputs[i].device);
		append_port_suffix(catalog->outputs[i].name,
			sizeof(catalog->outputs[i].name), channels);
	}
	if (hardware) {
		add_uncovered(catalog, devs, count);
		if (catalog->choice.automatic)
			route_apply_saved(catalog, catalog->choice.overrideId);
	}
	ensure_volumes(catalog);
	write_catalog_file(catalog, devs, count);
	if (!hardware)
		return;
	save_cache(devs, count);
	if (catalog->choice.card >= 0) {
		char sink[32];
		snprintf(sink, sizeof(sink), "hw:%d,%d\n", catalog->choice.card,
			catalog->choice.device);
		write_atomic(kanso_session::AudioFile("sink").c_str(), sink);
	}
	write_devices_file(devs, count);
	apply_volumes(catalog);
	if (count > 0 && write_conf(devs, count) == 0)
		maybe_restart(devs, count);
	restart_for_pick(catalog);
	char sinkNode[64];
	sinkNode[0] = '\0';
	if (catalog->choice.card >= 0) {
		node_name(sinkNode, sizeof(sinkNode), SND_PCM_STREAM_PLAYBACK,
			catalog->choice.card, catalog->choice.device);
		set_metadata("default.audio.sink", sinkNode);
	} else if (strncmp(catalog->choice.id, "bluetooth:", 10) == 0) {
		route_bluetooth_node(catalog->choice.id, sinkNode, sizeof(sinkNode));
		set_metadata("default.audio.sink", sinkNode);
	}
	const PcmDev* source = capture_for(catalog, devs, count);
	if (source != NULL)
		set_metadata("default.audio.source", source->node);
	link_default(sinkNode, source != NULL ? source->node : NULL);
}

}  // namespace media
}  // namespace kanso
