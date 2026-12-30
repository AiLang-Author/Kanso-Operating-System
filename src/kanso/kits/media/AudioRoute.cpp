#include "AudioRoute.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace kanso {
namespace media {

namespace {

bool
contains(const char* s, const char* part)
{
	return s != nullptr && part != nullptr && strstr(s, part) != nullptr;
}

bool
is_jack_name(const char* name)
{
	return contains(name, " Jack") && !contains(name, "Phantom");
}

// A jack the hardware cannot sense, or a speaker wired inside the machine.
// The kernel always reports it as on, so that says nothing about use.
bool
is_unsensed_output(const char* name)
{
	return contains(name, " Phantom Jack") && !contains(name, "Mic")
		&& (contains(name, "Headphone") || contains(name, "Line Out")
			|| contains(name, "Speaker"));
}

bool
is_hdmi_name(const char* name)
{
	return is_jack_name(name) && strncmp(name, "HDMI/DP,pcm=", 12) == 0;
}

bool
is_analog_out_name(const char* name)
{
	return contains(name, "Headphone") || contains(name, "Line Out")
		|| contains(name, "Speaker");
}

bool
is_input_jack(const char* name)
{
	if (contains(name, "Mic"))
		return true;
	// "Line Jack" is the line input. "Line Out" is not.
	return contains(name, "Line Jack");
}

// A USB card is listed once, as itself. Its mixer names add nothing.
bool
is_usb_card(const RouteSnapshot* snap, int card)
{
	for (int i = 0; i < snap->usbCount; i++) {
		if (snap->usbs[i].card == card)
			return true;
	}
	return false;
}

int
hdmi_pcm(const char* name)
{
	return atoi(name + 12);
}

int
hdmi_slot_of(const RouteSnapshot* snap, int index)
{
	int slot = 0;
	for (int j = 0; j < index; j++) {
		if (snap->controls[j].card == snap->controls[index].card
			&& is_hdmi_name(snap->controls[j].name))
			slot++;
	}
	return slot;
}

const RouteEld*
eld_for(const RouteSnapshot* snap, int card, int pcm)
{
	for (int i = 0; i < snap->eldCount; i++) {
		if (snap->elds[i].card == card && snap->elds[i].pcm == pcm)
			return &snap->elds[i];
	}
	return nullptr;
}

bool
hdmi_takes_audio(const RouteSnapshot* snap, int card, int pcm)
{
	const RouteEld* eld = eld_for(snap, card, pcm);
	if (eld == nullptr)
		return true;
	return eld->audio != 0;
}

void
copy_text(char* dst, size_t dstSize, const char* src)
{
	if (dstSize == 0)
		return;
	if (src == nullptr)
		src = "";
	snprintf(dst, dstSize, "%s", src);
}

void
human_analog(const char* jack, char* out, size_t outSize)
{
	if (contains(jack, "Headphone"))
		copy_text(out, outSize, "Headphones");
	else if (contains(jack, "Surround"))
		copy_text(out, outSize, "Surround");
	else if (contains(jack, "Line Out"))
		copy_text(out, outSize, "Line out");
	else if (contains(jack, "Speaker"))
		copy_text(out, outSize, "Speakers");
	else
		copy_text(out, outSize, jack);
}

void
human_hdmi(const RouteSnapshot* snap, int card, int pcm, char* out,
	size_t outSize)
{
	const RouteEld* eld = eld_for(snap, card, pcm);
	if (eld != nullptr && eld->name[0] != '\0')
		snprintf(out, outSize, "%s (HDMI)", eld->name);
	else
		copy_text(out, outSize, "HDMI");
}

bool
push_output(RouteCatalog* catalog, const RouteOutput& output)
{
	if (catalog->count >= kRouteMaxOutputs)
		return false;
	for (int i = 0; i < catalog->count; i++) {
		if (strcmp(catalog->outputs[i].id, output.id) == 0)
			return true;
	}
	catalog->outputs[catalog->count++] = output;
	return true;
}

const RouteOutput*
find_output(const RouteCatalog* catalog, const char* id)
{
	if (id == nullptr || id[0] == '\0')
		return nullptr;
	for (int i = 0; i < catalog->count; i++) {
		if (strcmp(catalog->outputs[i].id, id) == 0)
			return &catalog->outputs[i];
	}
	return nullptr;
}

void
choice_from_output(RouteChoice* choice, const RouteOutput* output,
	const char* why, int automatic, int fellBack, const char* overrideId)
{
	memset(choice, 0, sizeof(*choice));
	copy_text(choice->id, sizeof(choice->id), output->id);
	copy_text(choice->name, sizeof(choice->name), output->name);
	choice->card = output->card;
	choice->device = output->device;
	choice->hdmiSlot = output->hdmiSlot;
	choice->automatic = automatic;
	choice->fellBack = fellBack;
	copy_text(choice->why, sizeof(choice->why), why);
	copy_text(choice->overrideId, sizeof(choice->overrideId),
		overrideId != nullptr ? overrideId : "");
}

const RouteOutput*
match_hardware(const RouteCatalog* catalog, int card, int device, int kind)
{
	for (int i = 0; i < catalog->count; i++) {
		const RouteOutput* output = &catalog->outputs[i];
		if (output->card == card && output->device == device
			&& (kind == 0 || output->kind == kind))
			return output;
	}
	for (int i = 0; i < catalog->count; i++) {
		if (catalog->outputs[i].card == card)
			return &catalog->outputs[i];
	}
	return catalog->count > 0 ? &catalog->outputs[0] : nullptr;
}

void
parse_control(const char* line, RouteSnapshot* out)
{
	if (out->controlCount >= kRouteMaxControls)
		return;
	RouteControl* ctl = &out->controls[out->controlCount];
	memset(ctl, 0, sizeof(*ctl));
	unsigned index = 0;
	int on = 0;
	char name[kRouteName];
	name[0] = '\0';
	if (sscanf(line, "%d\t%u\t%d\t%95[^\n]", &ctl->card, &index, &on, name) != 4)
		return;
	ctl->index = index;
	ctl->on = on;
	copy_text(ctl->name, sizeof(ctl->name), name);
	out->controlCount++;
}

void
parse_eld(const char* line, RouteSnapshot* out)
{
	if (out->eldCount >= kRouteMaxEld)
		return;
	RouteEld* eld = &out->elds[out->eldCount];
	memset(eld, 0, sizeof(*eld));
	char name[kRouteName];
	name[0] = '\0';
	if (sscanf(line, "eld\t%d\t%d\t%d\t%95[^\n]", &eld->card, &eld->pcm,
			&eld->audio, name) < 4)
		return;
	copy_text(eld->name, sizeof(eld->name), name);
	out->eldCount++;
}

void
parse_usb(const char* line, RouteSnapshot* out)
{
	if (out->usbCount >= kRouteMaxUsb)
		return;
	RouteUsb* usb = &out->usbs[out->usbCount];
	memset(usb, 0, sizeof(*usb));
	char name[kRouteName];
	name[0] = '\0';
	if (sscanf(line, "usb\t%d\t%95[^\n]", &usb->card, name) < 2)
		return;
	copy_text(usb->name, sizeof(usb->name), name);
	out->usbCount++;
}

void
parse_bluetooth(const char* line, RouteSnapshot* out)
{
	if (out->bluetoothCount >= kRouteMaxBluetooth)
		return;
	RouteBluetooth* speaker = &out->bluetooths[out->bluetoothCount];
	memset(speaker, 0, sizeof(*speaker));
	if (sscanf(line, "bluetooth\t%23[^\t]\t%95[^\n]", speaker->address,
			speaker->name) == 2)
		out->bluetoothCount++;
}

}  // namespace

void
route_parse(const char* text, RouteSnapshot* out)
{
	memset(out, 0, sizeof(*out));
	if (text == nullptr)
		return;
	const char* cursor = text;
	while (*cursor != '\0') {
		char line[256];
		size_t n = 0;
		while (cursor[n] != '\0' && cursor[n] != '\n' && n + 1 < sizeof(line))
			n++;
		memcpy(line, cursor, n);
		line[n] = '\0';
		cursor += n;
		if (*cursor == '\n')
			cursor++;
		if (line[0] == '\0' || line[0] == '#')
			continue;
		if (strncmp(line, "eld\t", 4) == 0)
			parse_eld(line, out);
		else if (strncmp(line, "usb\t", 4) == 0)
			parse_usb(line, out);
		else if (strncmp(line, "bluetooth\t", 10) == 0)
			parse_bluetooth(line, out);
		else
			parse_control(line, out);
	}
}

void
route_list(const RouteSnapshot* snap, RouteCatalog* catalog)
{
	int volume = catalog->volume;
	memset(catalog, 0, sizeof(*catalog));
	catalog->volume = volume > 0 ? volume : 80;

	for (int i = 0; i < snap->bluetoothCount; i++) {
		RouteOutput output;
		memset(&output, 0, sizeof(output));
		snprintf(output.id, sizeof(output.id), "bluetooth:%s",
			snap->bluetooths[i].address);
		copy_text(output.name, sizeof(output.name), snap->bluetooths[i].name);
		output.connected = 1;
		output.takesAudio = 1;
		output.card = -1;
		output.device = -1;
		output.hdmiSlot = -1;
		output.kind = kRouteBluetooth;
		push_output(catalog, output);
	}

	for (int i = 0; i < snap->controlCount; i++) {
		const RouteControl* ctl = &snap->controls[i];
		if (!is_jack_name(ctl->name) || is_input_jack(ctl->name))
			continue;
		if (is_hdmi_name(ctl->name))
			continue;
		if (!is_analog_out_name(ctl->name))
			continue;
		RouteOutput output;
		memset(&output, 0, sizeof(output));
		snprintf(output.id, sizeof(output.id), "analog:%d:%s", ctl->card,
			ctl->name);
		human_analog(ctl->name, output.name, sizeof(output.name));
		output.connected = ctl->on ? 1 : 0;
		output.takesAudio = 1;
		output.card = ctl->card;
		output.device = 0;
		output.hdmiSlot = -1;
		output.kind = kRouteAnalog;
		push_output(catalog, output);
	}

	for (int i = 0; i < snap->usbCount; i++) {
		RouteOutput output;
		memset(&output, 0, sizeof(output));
		snprintf(output.id, sizeof(output.id), "usb:%d:%s", snap->usbs[i].card,
			snap->usbs[i].name);
		if (snap->usbs[i].name[0] != '\0')
			copy_text(output.name, sizeof(output.name), snap->usbs[i].name);
		else
			snprintf(output.name, sizeof(output.name), "USB audio %d",
				snap->usbs[i].card);
		output.connected = 1;
		output.takesAudio = 1;
		output.card = snap->usbs[i].card;
		output.device = 0;
		output.hdmiSlot = -1;
		output.kind = kRouteUsb;
		push_output(catalog, output);
	}

	for (int i = 0; i < snap->controlCount; i++) {
		const RouteControl* ctl = &snap->controls[i];
		if (!is_hdmi_name(ctl->name))
			continue;
		int pcm = hdmi_pcm(ctl->name);
		const RouteEld* eld = eld_for(snap, ctl->card, pcm);
		RouteOutput output;
		memset(&output, 0, sizeof(output));
		snprintf(output.id, sizeof(output.id), "hdmi:%d:%d", ctl->card, pcm);
		human_hdmi(snap, ctl->card, pcm, output.name, sizeof(output.name));
		output.connected = ctl->on ? 1 : 0;
		output.takesAudio = (eld != nullptr && eld->audio == 0) ? 0 : 1;
		output.card = ctl->card;
		output.device = pcm;
		output.hdmiSlot = hdmi_slot_of(snap, i);
		output.kind = kRouteHdmi;
		push_output(catalog, output);
	}

	// Outputs without sensing. They are listed so they can be picked, and the
	// automatic rule does not count them as plugged in.
	for (int i = 0; i < snap->controlCount; i++) {
		const RouteControl* ctl = &snap->controls[i];
		if (!is_unsensed_output(ctl->name))
			continue;
		RouteOutput output;
		memset(&output, 0, sizeof(output));
		if (contains(ctl->name, "Speaker"))
			snprintf(output.id, sizeof(output.id), "builtin:%d", ctl->card);
		else
			snprintf(output.id, sizeof(output.id), "builtin:%d:%.70s",
				ctl->card, ctl->name);
		human_analog(ctl->name, output.name, sizeof(output.name));
		output.connected = 1;
		output.takesAudio = 1;
		output.card = ctl->card;
		output.device = 0;
		output.hdmiSlot = -1;
		output.kind = kRouteBuiltin;
		push_output(catalog, output);
	}

	// A speaker with a mixer control but no jack entry at all.
	for (int i = 0; i < snap->controlCount; i++) {
		const RouteControl* ctl = &snap->controls[i];
		if (!contains(ctl->name, "Speaker") || contains(ctl->name, " Jack")
			|| is_usb_card(snap, ctl->card))
			continue;
		bool listed = false;
		for (int o = 0; o < catalog->count; o++) {
			if (catalog->outputs[o].card == ctl->card
				&& contains(catalog->outputs[o].id, "Speaker"))
				listed = true;
		}
		if (listed)
			continue;
		RouteOutput output;
		memset(&output, 0, sizeof(output));
		snprintf(output.id, sizeof(output.id), "builtin:%d", ctl->card);
		copy_text(output.name, sizeof(output.name), "Speakers");
		output.connected = 1;
		output.takesAudio = 1;
		output.card = ctl->card;
		output.device = 0;
		output.hdmiSlot = -1;
		output.kind = kRouteBuiltin;
		push_output(catalog, output);
	}

	bool sawAnalog = false;
	for (int i = 0; i < catalog->count; i++) {
		if (catalog->outputs[i].kind == kRouteAnalog
			|| catalog->outputs[i].kind == kRouteBuiltin)
			sawAnalog = true;
	}
	if (!sawAnalog) {
		for (int i = 0; i < snap->controlCount; i++) {
			const RouteControl* ctl = &snap->controls[i];
			if (is_hdmi_name(ctl->name) || !is_analog_out_name(ctl->name)
				|| is_usb_card(snap, ctl->card))
				continue;
			RouteOutput output;
			memset(&output, 0, sizeof(output));
			snprintf(output.id, sizeof(output.id), "builtin:%d", ctl->card);
			copy_text(output.name, sizeof(output.name), "Speakers");
			output.connected = 1;
			output.takesAudio = 1;
			output.card = ctl->card;
			output.device = 0;
			output.hdmiSlot = -1;
			output.kind = kRouteBuiltin;
			push_output(catalog, output);
			break;
		}
	}
}

int
route_decide(const RouteSnapshot* snap, int* card, int* device, int* hdmiSlot,
	const char** why)
{
	for (int i = 0; i < snap->controlCount; i++) {
		const RouteControl* ctl = &snap->controls[i];
		if (is_jack_name(ctl->name) && !is_hdmi_name(ctl->name)
			&& !is_input_jack(ctl->name) && is_analog_out_name(ctl->name)
			&& ctl->on) {
			*card = ctl->card;
			*device = 0;
			*hdmiSlot = -1;
			*why = "analog jack in use";
			return 0;
		}
	}
	if (snap->usbCount > 0) {
		*card = snap->usbs[0].card;
		*device = 0;
		*hdmiSlot = -1;
		*why = "USB audio connected";
		return 0;
	}
	for (int i = 0; i < snap->controlCount; i++) {
		const RouteControl* ctl = &snap->controls[i];
		if (!is_hdmi_name(ctl->name) || !ctl->on)
			continue;
		int pcm = hdmi_pcm(ctl->name);
		if (!hdmi_takes_audio(snap, ctl->card, pcm))
			continue;
		*card = ctl->card;
		*device = pcm;
		*hdmiSlot = hdmi_slot_of(snap, i);
		*why = "HDMI/DP display connected";
		return 0;
	}
	for (int i = 0; i < snap->controlCount; i++) {
		const RouteControl* ctl = &snap->controls[i];
		if (!is_hdmi_name(ctl->name) && is_analog_out_name(ctl->name)
			&& !is_input_jack(ctl->name)) {
			*card = ctl->card;
			*device = 0;
			*hdmiSlot = -1;
			*why = "no jack in use";
			return 0;
		}
	}
	if (snap->controlCount > 0) {
		*card = snap->controls[0].card;
		*device = 0;
		*hdmiSlot = -1;
		*why = "only card";
		return 0;
	}
	return -1;
}

void
route_choose(const RouteSnapshot* snap, const char* overrideId,
	RouteCatalog* catalog)
{
	route_list(snap, catalog);
	int card = 0;
	int device = 0;
	int slot = -1;
	const char* why = "";
	bool haveCard = route_decide(snap, &card, &device, &slot, &why) == 0;
	if (!haveCard && snap->bluetoothCount == 0) {
		memset(&catalog->choice, 0, sizeof(catalog->choice));
		catalog->choice.card = -1;
		catalog->choice.device = -1;
		catalog->choice.hdmiSlot = -1;
		copy_text(catalog->choice.why, sizeof(catalog->choice.why), "none");
		return;
	}

	int kind = 0;
	if (strcmp(why, "analog jack in use") == 0)
		kind = kRouteAnalog;
	else if (strcmp(why, "USB audio connected") == 0)
		kind = kRouteUsb;
	else if (strcmp(why, "HDMI/DP display connected") == 0)
		kind = kRouteHdmi;
	else if (strcmp(why, "no jack in use") == 0)
		kind = kRouteBuiltin;
	const RouteOutput* automatic = nullptr;
	// Somebody switched the headset on to hear something.
	if (snap->bluetoothCount > 0) {
		automatic = &catalog->outputs[0];
		card = device = slot = -1;
		why = "Bluetooth speaker connected";
	}
	if (automatic == nullptr && kind == kRouteAnalog) {
		for (int i = 0; i < catalog->count; i++) {
			const RouteOutput* output = &catalog->outputs[i];
			if (output->kind == kRouteAnalog && output->card == card
				&& output->connected) {
				automatic = output;
				break;
			}
		}
	}
	if (automatic == nullptr)
		automatic = match_hardware(catalog, card, device, kind);
	if (automatic == nullptr && catalog->count > 0)
		automatic = &catalog->outputs[0];

	if (automatic != nullptr) {
		choice_from_output(&catalog->choice, automatic, why, 1,
			(overrideId != nullptr && overrideId[0] != '\0'
				&& strcmp(overrideId, "-") != 0) ? 1 : 0,
			overrideId);
		catalog->choice.card = card;
		catalog->choice.device = device;
		catalog->choice.hdmiSlot = slot;
	}
	route_apply_saved(catalog, overrideId);
}

bool
route_apply_saved(RouteCatalog* catalog, const char* overrideId)
{
	const RouteOutput* forced = find_output(catalog, overrideId);
	int card = 0;
	int device = 0;
	if (forced == nullptr && overrideId != nullptr
		&& sscanf(overrideId, "kanso-play-%d-%d", &card, &device) == 2) {
		for (int i = 0; i < catalog->count; i++) {
			const RouteOutput* output = &catalog->outputs[i];
			if (output->card != card || output->device != device)
				continue;
			// Several jacks can share one device. Name the one in use.
			if (forced == nullptr
				|| (!forced->connected && output->connected))
				forced = output;
		}
	}
	if (forced == nullptr)
		return false;
	// choice_from_output clears the choice, and overrideId may be in it.
	char saved[kRouteName];
	copy_text(saved, sizeof(saved), overrideId);
	choice_from_output(&catalog->choice, forced, "manual", 0, 0, saved);
	return true;
}

void
route_bluetooth_node(const char* id, char* out, size_t outSize)
{
	if (strncmp(id, "bluetooth:", 10) == 0)
		id += 10;
	snprintf(out, outSize, "bluetooth_output.%s", id);
	for (char* c = out; *c != '\0'; c++) {
		if (*c == ':')
			*c = '_';
	}
}

void
route_choice_line(const RouteChoice* choice, char* out, size_t outSize)
{
	if (choice == nullptr || choice->card < 0) {
		copy_text(out, outSize, "");
		return;
	}
	snprintf(out, outSize, "hw:%d,%d slot %d (%s)", choice->card,
		choice->device, choice->hdmiSlot, choice->why);
}

int
route_write_catalog(const RouteCatalog* catalog, char* out, size_t outSize)
{
	if (catalog == nullptr || out == nullptr || outSize == 0)
		return -1;
	int wrote = snprintf(out, outSize,
		"choice %s\nautomatic %d\nwhy %s\nvolume %d\nfellback %d\noverride %s\n",
		catalog->choice.id, catalog->choice.automatic, catalog->choice.why,
		catalog->volume,
		catalog->choice.fellBack,
		catalog->choice.overrideId[0] != '\0' ? catalog->choice.overrideId
			: "-");
	if (wrote < 0 || static_cast<size_t>(wrote) >= outSize)
		return -1;
	for (int i = 0; i < catalog->count; i++) {
		const RouteOutput* output = &catalog->outputs[i];
		int next = snprintf(out + wrote, outSize - static_cast<size_t>(wrote),
			"output\t%s\t%d\t%d\t%d\t%d\t%d\t%s\n", output->id,
			output->connected, output->takesAudio, output->card,
			output->device, output->hdmiSlot, output->name);
		if (next < 0
			|| static_cast<size_t>(wrote + next) >= outSize)
			return -1;
		wrote += next;
	}
	return wrote;
}

int
route_read_catalog(const char* text, RouteCatalog* catalog)
{
	if (text == nullptr || catalog == nullptr)
		return -1;
	memset(catalog, 0, sizeof(*catalog));
	catalog->choice.card = -1;
	catalog->choice.hdmiSlot = -1;
	catalog->volume = 80;
	const char* cursor = text;
	while (*cursor != '\0') {
		char line[512];
		size_t n = 0;
		while (cursor[n] != '\0' && cursor[n] != '\n' && n + 1 < sizeof(line))
			n++;
		memcpy(line, cursor, n);
		line[n] = '\0';
		cursor += n;
		if (*cursor == '\n')
			cursor++;
		if (strncmp(line, "choice ", 7) == 0)
			copy_text(catalog->choice.id, sizeof(catalog->choice.id), line + 7);
		else if (strncmp(line, "automatic ", 10) == 0)
			catalog->choice.automatic = atoi(line + 10);
		else if (strncmp(line, "why ", 4) == 0)
			copy_text(catalog->choice.why, sizeof(catalog->choice.why), line + 4);
		else if (strncmp(line, "volume ", 7) == 0)
			catalog->volume = atoi(line + 7);
		else if (strncmp(line, "fellback ", 9) == 0)
			catalog->choice.fellBack = atoi(line + 9);
		else if (strncmp(line, "override ", 9) == 0) {
			if (strcmp(line + 9, "-") != 0)
				copy_text(catalog->choice.overrideId,
					sizeof(catalog->choice.overrideId), line + 9);
		} else if (strncmp(line, "output\t", 7) == 0
			|| strncmp(line, "output ", 7) == 0) {
			if (catalog->count >= kRouteMaxOutputs)
				continue;
			RouteOutput* output = &catalog->outputs[catalog->count];
			memset(output, 0, sizeof(*output));
			char id[kRouteName];
			char name[kRouteName];
			id[0] = '\0';
			name[0] = '\0';
			int connected = 0;
			int audio = 0;
			int card = 0;
			int device = 0;
			int slot = -1;
			const char* fields = line + 7;
			bool tabs = line[6] == '\t';
			int got = tabs
				? sscanf(fields, "%95[^\t]\t%d\t%d\t%d\t%d\t%d\t%95[^\n]", id,
					&connected, &audio, &card, &device, &slot, name)
				: sscanf(fields, "%95s %d %d %d %d %d %95[^\n]", id,
					&connected, &audio, &card, &device, &slot, name);
			if (got < 7)
				continue;
			copy_text(output->id, sizeof(output->id), id);
			copy_text(output->name, sizeof(output->name), name);
			output->connected = connected;
			output->takesAudio = audio;
			output->card = card;
			output->device = device;
			output->hdmiSlot = slot;
			if (strncmp(id, "analog:", 7) == 0)
				output->kind = kRouteAnalog;
			else if (strncmp(id, "hdmi:", 5) == 0)
				output->kind = kRouteHdmi;
			else if (strncmp(id, "usb:", 4) == 0)
				output->kind = kRouteUsb;
			else
				output->kind = kRouteBuiltin;
			catalog->count++;
		}
	}
	const RouteOutput* chosen = find_output(catalog, catalog->choice.id);
	if (chosen != nullptr) {
		copy_text(catalog->choice.name, sizeof(catalog->choice.name),
			chosen->name);
		catalog->choice.card = chosen->card;
		catalog->choice.device = chosen->device;
		catalog->choice.hdmiSlot = chosen->hdmiSlot;
	}
	return 0;
}


int
route_read_volumes(const char* text, RouteVolume* out, int maxCount)
{
	if (out == nullptr || maxCount <= 0)
		return -1;
	if (text == nullptr)
		return 0;
	int count = 0;
	const char* cursor = text;
	while (*cursor != '\0' && count < maxCount) {
		char line[160];
		size_t n = 0;
		while (cursor[n] != '\0' && cursor[n] != '\n' && n + 1 < sizeof(line))
			n++;
		memcpy(line, cursor, n);
		line[n] = '\0';
		cursor += n;
		if (*cursor == '\n')
			cursor++;
		char id[kRouteName];
		int percent = 0;
		id[0] = '\0';
		if (sscanf(line, "%95[^\t]\t%d", id, &percent) != 2)
			continue;
		if (id[0] == '\0')
			continue;
		if (percent < 0)
			percent = 0;
		if (percent > 100)
			percent = 100;
		copy_text(out[count].id, sizeof(out[count].id), id);
		out[count].percent = percent;
		count++;
	}
	return count;
}


int
route_upsert_volume(const char* text, const char* id, int percent,
	char* out, size_t outSize)
{
	if (id == nullptr || id[0] == '\0' || out == nullptr || outSize == 0)
		return -1;
	if (strchr(id, '\t') != nullptr || strchr(id, '\n') != nullptr)
		return -1;
	if (percent < 0)
		percent = 0;
	if (percent > 100)
		percent = 100;
	RouteVolume items[kRouteMaxOutputs];
	int count = route_read_volumes(text != nullptr ? text : "", items,
		kRouteMaxOutputs);
	if (count < 0)
		return -1;
	bool found = false;
	for (int i = 0; i < count; i++) {
		if (strcmp(items[i].id, id) == 0) {
			items[i].percent = percent;
			found = true;
		}
	}
	if (!found) {
		if (count >= kRouteMaxOutputs)
			return -1;
		copy_text(items[count].id, sizeof(items[count].id), id);
		items[count].percent = percent;
		count++;
	}
	size_t used = 0;
	if (outSize < 1)
		return -1;
	out[0] = '\0';
	for (int i = 0; i < count; i++) {
		int wrote = snprintf(out + used, outSize - used, "%s\t%d\n",
			items[i].id, items[i].percent);
		if (wrote < 0 || used + static_cast<size_t>(wrote) >= outSize)
			return -1;
		used += static_cast<size_t>(wrote);
	}
	return static_cast<int>(used);
}

}  // namespace media
}  // namespace kanso
