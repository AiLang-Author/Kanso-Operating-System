#include "AudioRoute.h"

#include <gtest/gtest.h>

#include <stdio.h>
#include <string.h>

#include <string>

namespace {

using kanso::media::RouteCatalog;
using kanso::media::RouteSnapshot;
using kanso::media::route_choice_line;
using kanso::media::route_choose;
using kanso::media::route_parse;
using kanso::media::route_read_catalog;
using kanso::media::route_write_catalog;

const char kPc[] =
	"0\t0\t0\tIEC958 Playback Switch\n"
	"0\t0\t0\tFront Mic Jack\n"
	"0\t0\t0\tLine Jack\n"
	"0\t0\t0\tLine Out Front Jack\n"
	"0\t0\t0\tLine Out Surround Jack\n"
	"0\t0\t0\tFront Headphone Jack\n"
	"0\t0\t1\tSPDIF Phantom Jack\n"
	"0\t0\t0\tHeadphone Playback Switch\n"
	"1\t0\t0\tHDMI/DP,pcm=3 Jack\n"
	"1\t0\t0\tIEC958 Playback Switch\n"
	"1\t0\t0\tHDMI/DP,pcm=7 Jack\n"
	"1\t1\t0\tIEC958 Playback Switch\n"
	"1\t0\t0\tHDMI/DP,pcm=8 Jack\n"
	"1\t2\t0\tIEC958 Playback Switch\n"
	"1\t0\t0\tHDMI/DP,pcm=9 Jack\n"
	"1\t3\t0\tIEC958 Playback Switch\n"
	"1\t0\t0\tHDMI/DP,pcm=10 Jack\n"
	"1\t4\t0\tIEC958 Playback Switch\n"
	"1\t0\t1\tHDMI/DP,pcm=11 Jack\n"
	"1\t5\t0\tIEC958 Playback Switch\n";

void
expect_line(const char* text, const char* overrideId, const char* want)
{
	RouteSnapshot snap;
	route_parse(text, &snap);
	RouteCatalog catalog;
	memset(&catalog, 0, sizeof(catalog));
	route_choose(&snap, overrideId, &catalog);
	char line[128];
	route_choice_line(&catalog.choice, line, sizeof(line));
	EXPECT_STREQ(line, want);
}

}  // namespace

TEST(MediaRoute, TvOnHdmiJacksEmpty)
{
	expect_line(kPc, nullptr, "hw:1,11 slot 5 (HDMI/DP display connected)");
}

TEST(MediaRoute, HeadphonesBeatTheTv)
{
	std::string text = kPc;
	const char* from = "0\t0\t0\tFront Headphone Jack";
	const char* to = "0\t0\t1\tFront Headphone Jack";
	auto at = text.find(from);
	ASSERT_NE(at, std::string::npos);
	text.replace(at, strlen(from), to);
	expect_line(text.c_str(), nullptr, "hw:0,0 slot -1 (analog jack in use)");

	RouteSnapshot snap;
	route_parse(text.c_str(), &snap);
	RouteCatalog catalog;
	memset(&catalog, 0, sizeof(catalog));
	route_choose(&snap, nullptr, &catalog);
	EXPECT_STREQ(catalog.choice.name, "Headphones");
	EXPECT_EQ(catalog.choice.automatic, 1);
}

TEST(MediaRoute, LineInIsNotAnOutput)
{
	std::string text = kPc;
	const char* from = "0\t0\t0\tLine Jack";
	const char* to = "0\t0\t1\tLine Jack";
	auto at = text.find(from);
	ASSERT_NE(at, std::string::npos);
	text.replace(at, strlen(from), to);
	expect_line(text.c_str(), nullptr, "hw:1,11 slot 5 (HDMI/DP display connected)");
}

TEST(MediaRoute, NothingConnectedUsesAnalog)
{
	std::string text = kPc;
	const char* from = "1\t0\t1\tHDMI/DP,pcm=11 Jack";
	const char* to = "1\t0\t0\tHDMI/DP,pcm=11 Jack";
	auto at = text.find(from);
	ASSERT_NE(at, std::string::npos);
	text.replace(at, strlen(from), to);
	expect_line(text.c_str(), nullptr, "hw:0,0 slot -1 (no jack in use)");
}

TEST(MediaRoute, LaptopPhantomSpeakers)
{
	expect_line(
		"0\t0\t1\tSpeaker Phantom Jack\n"
		"0\t0\t0\tHeadphone Jack\n"
		"0\t0\t0\tSpeaker Playback Switch\n"
		"0\t0\t0\tHDMI/DP,pcm=3 Jack\n",
		nullptr, "hw:0,0 slot -1 (no jack in use)");
}

TEST(MediaRoute, HdmiOnly)
{
	expect_line(
		"0\t0\t1\tHDMI/DP,pcm=3 Jack\n"
		"0\t0\t0\tIEC958 Playback Switch\n",
		nullptr, "hw:0,3 slot 0 (HDMI/DP display connected)");
}

TEST(MediaRoute, EmptyInputFails)
{
	RouteSnapshot snap;
	route_parse("", &snap);
	int card = 0;
	int device = 0;
	int slot = 0;
	const char* why = "";
	EXPECT_EQ(kanso::media::route_decide(&snap, &card, &device, &slot, &why),
		-1);
}

TEST(MediaRoute, EldNameAndSilentHdmi)
{
	const char* text =
		"0\t0\t0\tFront Headphone Jack\n"
		"1\t0\t1\tHDMI/DP,pcm=11 Jack\n"
		"eld\t1\t11\t1\tSAMSUNG\n";
	RouteSnapshot snap;
	route_parse(text, &snap);
	RouteCatalog catalog;
	memset(&catalog, 0, sizeof(catalog));
	route_choose(&snap, nullptr, &catalog);
	EXPECT_STREQ(catalog.choice.name, "SAMSUNG (HDMI)");
	EXPECT_STREQ(catalog.choice.why, "HDMI/DP display connected");

	const char* silent =
		"0\t0\t0\tHeadphone Playback Switch\n"
		"1\t0\t1\tHDMI/DP,pcm=11 Jack\n"
		"eld\t1\t11\t0\tSAMSUNG\n";
	route_parse(silent, &snap);
	route_choose(&snap, nullptr, &catalog);
	EXPECT_STREQ(catalog.choice.why, "no jack in use");
	bool listed = false;
	for (int i = 0; i < catalog.count; i++) {
		if (strcmp(catalog.outputs[i].name, "SAMSUNG (HDMI)") == 0) {
			listed = true;
			EXPECT_EQ(catalog.outputs[i].takesAudio, 0);
			EXPECT_EQ(catalog.outputs[i].connected, 1);
		}
	}
	EXPECT_TRUE(listed);
}

TEST(MediaRoute, UsbBetweenAnalogAndHdmi)
{
	const char* withJack =
		"0\t0\t1\tFront Headphone Jack\n"
		"1\t0\t1\tHDMI/DP,pcm=3 Jack\n"
		"usb\t2\tUSB Headset\n";
	expect_line(withJack, nullptr, "hw:0,0 slot -1 (analog jack in use)");

	const char* usbOnly =
		"1\t0\t1\tHDMI/DP,pcm=3 Jack\n"
		"usb\t2\tUSB Headset\n";
	expect_line(usbOnly, nullptr, "hw:2,0 slot -1 (USB audio connected)");
}

TEST(MediaRoute, PickedOutputStaysWhenItsJackReadsEmpty)
{
	const char* tv =
		"0\t0\t0\tFront Headphone Jack\n"
		"1\t0\t1\tHDMI/DP,pcm=11 Jack\n"
		"eld\t1\t11\t1\tSAMSUNG\n";
	const char* phones =
		"0\t0\t1\tFront Headphone Jack\n"
		"1\t0\t1\tHDMI/DP,pcm=11 Jack\n"
		"eld\t1\t11\t1\tSAMSUNG\n";
	RouteSnapshot snap;
	RouteCatalog catalog;
	memset(&catalog, 0, sizeof(catalog));
	route_parse(tv, &snap);
	route_choose(&snap, nullptr, &catalog);
	EXPECT_STREQ(catalog.choice.id, "hdmi:1:11");

	route_parse(phones, &snap);
	route_choose(&snap, nullptr, &catalog);
	EXPECT_STREQ(catalog.choice.name, "Headphones");
	char saved[96];
	snprintf(saved, sizeof(saved), "%s", catalog.choice.id);

	route_parse(tv, &snap);
	route_choose(&snap, saved, &catalog);
	EXPECT_EQ(catalog.choice.fellBack, 0);
	EXPECT_EQ(catalog.choice.automatic, 0);
	EXPECT_EQ(catalog.choice.card, 0);
	EXPECT_STREQ(catalog.choice.why, "manual");
	EXPECT_STREQ(catalog.choice.overrideId, saved);

	char kept[96];
	snprintf(kept, sizeof(kept), "%s", catalog.choice.overrideId);
	route_parse(phones, &snap);
	route_choose(&snap, kept, &catalog);
	EXPECT_EQ(catalog.choice.automatic, 0);
	EXPECT_STREQ(catalog.choice.why, "manual");
	EXPECT_STREQ(catalog.choice.name, "Headphones");
}

namespace {

const char kMonitor[] =
	"0\t0\t1\tHDMI/DP,pcm=3 Jack\n"
	"eld\t0\t3\t1\tDELL\n";

void
choose(const std::string& text, const char* saved, RouteCatalog* catalog)
{
	RouteSnapshot snap;
	route_parse(text.c_str(), &snap);
	memset(catalog, 0, sizeof(*catalog));
	route_choose(&snap, saved, catalog);
}

int
named(const RouteCatalog& catalog, const char* name)
{
	int found = 0;
	for (int i = 0; i < catalog.count; i++) {
		if (strcmp(catalog.outputs[i].name, name) == 0)
			found++;
	}
	return found;
}

}  // namespace

TEST(MediaRoute, JackWithoutSensingIsListed)
{
	std::string text = std::string("0\t0\t0\tFront Headphone Jack\n"
		"0\t0\t1\tLine Out Phantom Jack\n"
		"0\t0\t1\tFront Headphone Mic Phantom Jack\n") + kMonitor;
	RouteCatalog catalog;
	choose(text, nullptr, &catalog);
	EXPECT_EQ(named(catalog, "Line out"), 1);
	EXPECT_EQ(named(catalog, "Headphones"), 1);
	EXPECT_STREQ(catalog.choice.id, "hdmi:0:3");

	choose(text, "builtin:0:Line Out Phantom Jack", &catalog);
	EXPECT_STREQ(catalog.choice.name, "Line out");
	EXPECT_EQ(catalog.choice.device, 0);
	EXPECT_STREQ(catalog.choice.why, "manual");
}

TEST(MediaRoute, BuiltInSpeakerIsListedBesideAHeadphoneJack)
{
	RouteCatalog catalog;
	choose(std::string("0\t0\t0\tHeadphone Jack\n"
		"0\t0\t1\tSpeaker Phantom Jack\n"
		"0\t0\t1\tSpeaker Playback Switch\n") + kMonitor, "builtin:0",
		&catalog);
	EXPECT_EQ(named(catalog, "Speakers"), 1);
	EXPECT_STREQ(catalog.choice.name, "Speakers");

	choose("0\t0\t0\tHeadphone Jack\n"
		"0\t0\t1\tSpeaker Playback Switch\n", nullptr, &catalog);
	EXPECT_EQ(named(catalog, "Speakers"), 1);
	EXPECT_EQ(catalog.count, 2);
	EXPECT_STREQ(catalog.choice.name, "Speakers");
}

TEST(MediaRoute, UsbCardIsListedOnce)
{
	RouteCatalog catalog;
	choose("0\t0\t0\tHeadphone Jack\n"
		"0\t0\t1\tSpeaker Playback Switch\n"
		"1\t0\t1\tSpeaker Playback Switch\n"
		"usb\t1\tHeadset\n", nullptr, &catalog);
	EXPECT_EQ(catalog.count, 3);
	EXPECT_EQ(named(catalog, "Speakers"), 1);
	EXPECT_EQ(named(catalog, "Headset"), 1);
	EXPECT_STREQ(catalog.choice.name, "Headset");
}

TEST(MediaRoute, NodeNamePicksTheDevice)
{
	std::string text = std::string("0\t0\t0\tLine Out Jack\n") + kMonitor;
	RouteCatalog catalog;
	choose(text, "kanso-play-0-0", &catalog);
	EXPECT_STREQ(catalog.choice.id, "analog:0:Line Out Jack");
	EXPECT_STREQ(catalog.choice.overrideId, "kanso-play-0-0");
	choose(text, "kanso-play-0-3", &catalog);
	EXPECT_EQ(catalog.choice.hdmiSlot, 0);
	EXPECT_STREQ(catalog.choice.why, "manual");
	choose(text, "-", &catalog);
	EXPECT_EQ(catalog.choice.automatic, 1);
	choose(text, "usb:2:Gone", &catalog);
	EXPECT_EQ(catalog.choice.automatic, 1);
	EXPECT_EQ(catalog.choice.fellBack, 1);
}

TEST(MediaRoute, SavedDeviceAddedLaterIsApplied)
{
	RouteCatalog catalog;
	choose(kMonitor, "kanso-play-0-1", &catalog);
	EXPECT_EQ(catalog.choice.automatic, 1);
	kanso::media::RouteOutput* extra = &catalog.outputs[catalog.count++];
	memset(extra, 0, sizeof(*extra));
	strcpy(extra->id, "device:0:1");
	extra->device = 1;
	extra->hdmiSlot = -1;
	EXPECT_TRUE(kanso::media::route_apply_saved(&catalog,
		catalog.choice.overrideId));
	EXPECT_EQ(catalog.choice.device, 1);
	EXPECT_STREQ(catalog.choice.overrideId, "kanso-play-0-1");
}

TEST(MediaRoute, BluetoothSpeakerPlaysWhileItIsOn)
{
	std::string text = std::string(kPc)
		+ "bluetooth\tAA:BB:CC:DD:EE:FF\tMy headphones\n";
	RouteSnapshot snap;
	route_parse(text.c_str(), &snap);
	RouteCatalog catalog;
	memset(&catalog, 0, sizeof(catalog));
	route_choose(&snap, nullptr, &catalog);
	EXPECT_STREQ(catalog.choice.id, "bluetooth:AA:BB:CC:DD:EE:FF");
	EXPECT_STREQ(catalog.choice.name, "My headphones");
	EXPECT_EQ(catalog.choice.card, -1);
	char node[96];
	kanso::media::route_bluetooth_node(catalog.choice.id, node, sizeof(node));
	EXPECT_STREQ(node, "bluetooth_output.AA_BB_CC_DD_EE_FF");

	// A picked output still wins.
	route_choose(&snap, "hdmi:1:11", &catalog);
	EXPECT_STREQ(catalog.choice.id, "hdmi:1:11");
	EXPECT_EQ(catalog.choice.card, 1);

	// Off again, and a PC with no sound card at all.
	expect_line(kPc, "bluetooth:AA:BB:CC:DD:EE:FF",
		"hw:1,11 slot 5 (HDMI/DP display connected)");
	route_parse("bluetooth\tAA:BB:CC:DD:EE:FF\tMy headphones\n", &snap);
	route_choose(&snap, nullptr, &catalog);
	EXPECT_STREQ(catalog.choice.id, "bluetooth:AA:BB:CC:DD:EE:FF");
}

TEST(MediaRoute, CatalogRoundTrip)
{
	RouteSnapshot snap;
	route_parse(kPc, &snap);
	RouteCatalog catalog;
	memset(&catalog, 0, sizeof(catalog));
	catalog.volume = 80;
	route_choose(&snap, nullptr, &catalog);
	char text[8192];
	ASSERT_GT(route_write_catalog(&catalog, text, sizeof(text)), 0);
	RouteCatalog back;
	ASSERT_EQ(route_read_catalog(text, &back), 0);
	EXPECT_STREQ(back.choice.id, catalog.choice.id);
	EXPECT_STREQ(back.choice.why, catalog.choice.why);
	EXPECT_EQ(back.count, catalog.count);
	EXPECT_EQ(back.volume, 80);
	EXPECT_STREQ(back.outputs[0].name, catalog.outputs[0].name);
}

TEST(MediaRoute, PortAndInputLinesStayOutOfTheList)
{
	const char* text =
		"choice analog:0:Front Headphone Jack\n"
		"automatic 1\n"
		"why analog jack in use\n"
		"volume 80\n"
		"fellback 0\n"
		"override -\n"
		"output\tanalog:0:Front Headphone Jack\t1\t1\t0\t0\t-1\tHeadphones (10 ports)\n"
		"port\tanalog:0:Front Headphone Jack\t0\tFL\n"
		"input\tcap:0:0\t0\t0\t2\tCapture 0:0\n";
	RouteCatalog catalog;
	ASSERT_EQ(route_read_catalog(text, &catalog), 0);
	EXPECT_EQ(catalog.count, 1);
	EXPECT_STREQ(catalog.outputs[0].name, "Headphones (10 ports)");
	EXPECT_STREQ(catalog.outputs[0].id, "analog:0:Front Headphone Jack");
}

TEST(MediaRoute, VolumeUpsertKeepsTheOtherOutputs)
{
	char out[512];
	ASSERT_GT(kanso::media::route_upsert_volume(
		"analog:0:Front Headphone Jack\t40\n", "builtin:1", 70, out,
		sizeof(out)), 0);
	kanso::media::RouteVolume items[8];
	int count = kanso::media::route_read_volumes(out, items, 8);
	ASSERT_EQ(count, 2);
	EXPECT_STREQ(items[0].id, "analog:0:Front Headphone Jack");
	EXPECT_EQ(items[0].percent, 40);
	EXPECT_STREQ(items[1].id, "builtin:1");
	EXPECT_EQ(items[1].percent, 70);

	ASSERT_GT(kanso::media::route_upsert_volume(out,
		"analog:0:Front Headphone Jack", 55, out, sizeof(out)), 0);
	count = kanso::media::route_read_volumes(out, items, 8);
	ASSERT_EQ(count, 2);
	EXPECT_EQ(items[0].percent, 55);
	EXPECT_EQ(items[1].percent, 70);
	ASSERT_GT(kanso::media::route_upsert_volume(out, "builtin:1", 140, out,
		sizeof(out)), 0);
	count = kanso::media::route_read_volumes(out, items, 8);
	EXPECT_EQ(items[1].percent, 100);
}
