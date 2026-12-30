// One place that names every output and picks the default.
// The rule is kanso-audio-route's: a Bluetooth speaker that is on, else a live analog output jack, else a
// USB device, else an HDMI/DP jack whose display takes audio, else the
// built-in analog card. A saved override wins while that output is
// still in the list, whatever its jack reports: sensing can be wrong. Jack text is the audio_route fixture format.
#ifndef KANSO_AUDIO_ROUTE_H
#define KANSO_AUDIO_ROUTE_H

#include <stddef.h>
#include <stdint.h>

namespace kanso {
namespace media {

enum {
	kRouteMaxControls = 512,
	kRouteMaxEld = 32,
	kRouteMaxUsb = 16,
	kRouteMaxBluetooth = 8,
	kRouteMaxOutputs = 64,
	kRouteName = 96
};

enum RouteKind {
	kRouteAnalog = 1,
	kRouteHdmi = 2,
	kRouteUsb = 3,
	kRouteBuiltin = 4,
	// Not a sound card: card and device are -1.
	kRouteBluetooth = 5
};

struct RouteControl {
	int			card;
	unsigned	index;
	int			on;
	char		name[kRouteName];
};

struct RouteEld {
	int		card;
	int		pcm;
	int		audio;
	char	name[kRouteName];
};

struct RouteUsb {
	int		card;
	char	name[kRouteName];
};

struct RouteBluetooth {
	char	address[24];
	char	name[kRouteName];
};

struct RouteOutput {
	char	id[kRouteName];
	char	name[kRouteName];
	int		connected;
	int		takesAudio;
	int		card;
	int		device;
	int		hdmiSlot;
	int		kind;
};

struct RouteChoice {
	char	id[kRouteName];
	char	name[kRouteName];
	int		card;
	int		device;
	int		hdmiSlot;
	int		automatic;
	int		fellBack;
	char	why[kRouteName];
	char	overrideId[kRouteName];
};

struct RouteSnapshot {
	RouteControl	controls[kRouteMaxControls];
	int				controlCount;
	RouteEld		elds[kRouteMaxEld];
	int				eldCount;
	RouteUsb		usbs[kRouteMaxUsb];
	int				usbCount;
	RouteBluetooth	bluetooths[kRouteMaxBluetooth];
	int				bluetoothCount;
};

struct RouteCatalog {
	RouteOutput	outputs[kRouteMaxOutputs];
	int			count;
	RouteChoice	choice;
	int			volume;
};

// Fixture text. A control line is card, index, on, name, separated by
// tabs. An ELD line is "eld", card, pcm, audio, name. A USB line is
// "usb", card, name. A Bluetooth line is "bluetooth", address, name. audio is 0 when the display does not take audio.
void route_parse(const char* text, RouteSnapshot* out);

// Fills outputs. Does not pick one.
void route_list(const RouteSnapshot* snap, RouteCatalog* catalog);

// The automatic rule for sound cards. Returns 0, or -1 when the snapshot has no card.
int route_decide(const RouteSnapshot* snap, int* card, int* device,
	int* hdmiSlot, const char** why);

// Applies the rule, then the override id when that id is listed.
// A missing override falls back to the rule and keeps the id.
void route_choose(const RouteSnapshot* snap, const char* overrideId,
	RouteCatalog* catalog);

// Makes the saved output the choice when it is listed. The id is an output
// id, or a node name "kanso-play-C-D" as Media preferences writes it. Call it
// again after adding outputs. Returns false when the output is not listed.
bool route_apply_saved(RouteCatalog* catalog, const char* overrideId);

// The name of the PipeWire node of a Bluetooth output, from the catalog id
// or the bare address.
void route_bluetooth_node(const char* id, char* out, size_t outSize);

// "hw:C,D slot S (why)". Empty when decide fails.
void route_choice_line(const RouteChoice* choice, char* out, size_t outSize);

// Round trip of the catalog the preferences and the policy share.
// Lines the reader does not know, including "port" and "input", are skipped.
int route_write_catalog(const RouteCatalog* catalog, char* out, size_t outSize);
int route_read_catalog(const char* text, RouteCatalog* catalog);

// One hardware level per output id. A line is id, tab, percent.
struct RouteVolume {
	char	id[kRouteName];
	int		percent;
};

int route_read_volumes(const char* text, RouteVolume* out, int maxCount);

// Replaces the percent for id, or appends it. Other ids stay. Percent is
// clamped to 0..100. text and out may be the same buffer.
int route_upsert_volume(const char* text, const char* id, int percent,
	char* out, size_t outSize);

}  // namespace media
}  // namespace kanso

#endif
