#include "DeviceNames.h"
#include "BondStore.h"
#include "Sdp.h"
#include "PanLink.h"
#include "SdpServer.h"

#include <cstdlib>
#include <string>

#include <thread>

#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

// One HID record: parser 0x0111, subclass 5, a four byte descriptor.
const std::vector<uint8> kHid = {
	0x35, 0x22, 0x35, 0x20,
	0x09, 0x02, 0x01, 0x09, 0x01, 0x11,
	0x09, 0x02, 0x02, 0x08, 0x05,
	0x09, 0x02, 0x06, 0x35, 0x0a, 0x35, 0x08, 0x08, 0x22,
	0x25, 0x04, 0x05, 0x01, 0x09, 0x05,
	0x09, 0x02, 0x04, 0x28, 0x01, 0x00
};

std::vector<uint8> Hid() {
	std::vector<uint8> record = kHid;
	record.resize(35);
	record[1] = (uint8)(record.size() - 2);
	record[3] = (uint8)(record.size() - 4);
	return record;
}

}  // namespace

TEST(Sdp, ReadsHidRecord) {
	Bond bond;
	ASSERT_TRUE(ParseHidRecord(Hid(), &bond));
	EXPECT_EQ(bond.parser, 0x0111);
	EXPECT_EQ(bond.subclass, 5);
	EXPECT_EQ(bond.descriptor, (std::vector<uint8>{ 0x05, 0x01, 0x09, 0x05 }));
}

TEST(Sdp, TruncatedRecordsAreRefused) {
	const std::vector<uint8> whole = Hid();
	for (size_t size = 0; size < 30; size++) {
		std::vector<uint8> cut(whole.begin(), whole.begin() + size);
		cut.shrink_to_fit();
		Bond bond;
		EXPECT_FALSE(ParseHidRecord(cut, &bond)) << size;
	}
}

TEST(Sdp, DeviceWithoutHidServiceIsNotAController) {
	Bond bond;
	EXPECT_FALSE(ParseHidRecord({ 0x35, 0x00 }, &bond));
}

// The reply comes late and in two parts, as an Xbox controller sends it.
TEST(Sdp, QueryJoinsAReplyInParts) {
	int ends[2];
	ASSERT_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ends), 0);
	std::thread device([&] {
		uint8 ask[64];
		EXPECT_EQ(recv(ends[1], ask, sizeof(ask), 0), 20);
		usleep(50000);
		const uint8 first[] = { 7, 0, 1, 0, 7, 0, 2, 0x35, 0x02, 2, 0xaa, 0xbb };
		send(ends[1], first, sizeof(first), 0);
		EXPECT_EQ(recv(ends[1], ask, sizeof(ask), 0), 22);
		EXPECT_EQ(ask[19], 2);
		EXPECT_EQ(ask[20], 0xaa);
		const uint8 second[] = { 7, 0, 2, 0, 5, 0, 2, 0x08, 0x05, 0 };
		send(ends[1], second, sizeof(second), 0);
	});
	std::vector<uint8> lists;
	EXPECT_TRUE(Bluetooth::SdpQuery(ends[0], 0x1124, &lists));
	device.join();
	EXPECT_EQ(lists, (std::vector<uint8>{ 0x35, 0x02, 0x08, 0x05 }));
	close(ends[0]);
	close(ends[1]);
}

TEST(BondStore, SurvivesRestartAndForgets) {
	char base[] = "/tmp/bondtestXXXXXX";
	ASSERT_NE(mkdtemp(base), nullptr);
	std::string dir = std::string(base) + "/bt";
	Bond bond;
	bond.address = "00:11:22:AA:BB:CC";
	bond.name = "Pad\nkey=00";
	for (int i = 0; i < 16; i++)
		bond.key[i] = (uint8)(i * 7);
	bond.keyType = 4;
	bond.descriptor = { 1, 2, 0xff };
	bond.vendor = 0x045e;
	{
		BondStore store(dir.c_str());
		ASSERT_EQ(store.Put(bond), B_OK);
		AdapterDefaults d;
		d.powered = false;
		d.name = "Desk";
		ASSERT_EQ(store.SetDefaults(d), B_OK);
		bond.address = "../../etc/x";
		EXPECT_NE(store.Put(bond), B_OK);
	}
	struct stat st;
	ASSERT_EQ(stat((dir + "/00:11:22:AA:BB:CC").c_str(), &st), 0);
	EXPECT_EQ(st.st_mode & 0777, 0600u);
	ASSERT_EQ(stat(dir.c_str(), &st), 0);
	EXPECT_EQ(st.st_mode & 0777, 0700u);

	BondStore again(dir.c_str());
	again.Load();
	Bond back;
	ASSERT_TRUE(again.Find("00:11:22:AA:BB:CC", &back));
	EXPECT_EQ(back.name, "Pad key=00");
	EXPECT_EQ(back.key[15], 105);
	EXPECT_EQ(back.descriptor, bond.descriptor);
	EXPECT_EQ(back.vendor, 0x045e);
	EXPECT_FALSE(again.Defaults().powered);
	EXPECT_TRUE(again.Defaults().ssp);
	EXPECT_EQ(again.Defaults().name, "Desk");

	again.Remove("00:11:22:AA:BB:CC");
	again.Load();
	EXPECT_TRUE(again.All().empty());
	unlink((dir + "/settings").c_str());
	rmdir(dir.c_str());
	rmdir(base);
}

namespace {

// Asks the way the kit asks a phone, through a socket, in small parts.
std::vector<uint8> AskThisPc(uint16 service, size_t room, int* parts) {
	int ends[2];
	EXPECT_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, ends), 0);
	std::thread server([&] {
		uint8 request[256];
		ssize_t got;
		while ((got = recv(ends[1], request, sizeof(request), 0)) > 0) {
			std::vector<uint8> reply = SdpAnswer(request, got, room);
			EXPECT_LE(reply.size(), room);
			send(ends[1], reply.data(), reply.size(), 0);
			(*parts)++;
		}
	});
	std::vector<uint8> lists;
	EXPECT_TRUE(Bluetooth::SdpQuery(ends[0], service, &lists));
	close(ends[0]);
	server.join();
	close(ends[1]);
	return lists;
}

}  // namespace

TEST(SdpServer, OffersFilesAndSound) {
	int whole = 0;
	std::vector<uint8> lists = AskThisPc(0x1105, 512, &whole);
	EXPECT_EQ(whole, 1);
	EXPECT_EQ(Bluetooth::SdpRfcommChannel(lists), 12);
	int parts = 0;
	EXPECT_EQ(AskThisPc(0x1105, 48, &parts), lists);
	EXPECT_GT(parts, 2);
	EXPECT_FALSE(Bluetooth::SdpHasRecord(AskThisPc(0x1124, 512, &parts)));
	// Sound has its own record, and a common protocol finds both.
	std::vector<uint8> sound = AskThisPc(0x110a, 512, &parts);
	EXPECT_TRUE(Bluetooth::SdpHasRecord(sound));
	EXPECT_NE(sound, lists);
	EXPECT_EQ(AskThisPc(0x0100, 48, &parts).size(),
		sound.size() + lists.size() - 2);
}

TEST(SdpServer, SurvivesGarbage) {
	std::vector<uint8> good = { 6, 0, 1, 0, 15, 0x35, 3, 0x19, 0x11, 5, 0xff,
		0xff, 0x35, 5, 0x0a, 0, 0, 0xff, 0xff, 0 };
	ASSERT_FALSE(SdpAnswer(good.data(), good.size(), 512).empty());
	uint32 x = 1;
	for (int i = 0; i < 20000; i++) {
		std::vector<uint8> bad = good;
		for (int j = 0; j < 3; j++) {
			x = x * 1103515245 + 12345;
			bad[(x >> 8) % bad.size()] = (uint8)(x >> 20);
		}
		bad.resize(bad.size() - (x >> 28) % 6);
		bad.shrink_to_fit();
		if (bad.size() >= 5 && (x & 1) != 0) {
			bad[3] = 0;
			bad[4] = (uint8)(bad.size() - 5);
		}
		EXPECT_LE(SdpAnswer(bad.data(), bad.size(), 512).size(), 512u);
	}
}


// A phone that first sends something else, then this answer.
static int
JoinWith(std::vector<uint8> answer)
{
	int pair[2];
	EXPECT_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair), 0);
	std::thread phone([&] {
		uint8 got[64];
		const uint8 want[] = { 1, 1, 2, 0x11, 0x16, 0x11, 0x15 };
		ssize_t size = recv(pair[1], got, sizeof(got), 0);
		EXPECT_EQ(size, (ssize_t)sizeof(want));
		EXPECT_EQ(memcmp(got, want, sizeof(want)), 0);
		const uint8 filter[] = { 1, 3, 0, 0 };
		send(pair[1], filter, sizeof(filter), 0);
		if (!answer.empty())
			send(pair[1], answer.data(), answer.size(), 0);
	});
	int result = BnepJoin(pair[0], 300);
	phone.join();
	close(pair[0]);
	close(pair[1]);
	return result;
}


TEST(PanLink, JoinsOnlyWhenThePhoneAgrees) {
	EXPECT_EQ(JoinWith({ 1, 2, 0, 0 }), 0);
	EXPECT_EQ(JoinWith({ 1, 2, 0, 4 }), 4);
	EXPECT_EQ(JoinWith({ 1, 2 }), -1);
	EXPECT_EQ(JoinWith({}), -1);
}


TEST(DeviceNames, MakerListNamesANamelessDevice)
{
	char path[] = "/tmp/makersXXXXXX";
	int fd = mkstemp(path);
	ASSERT_GE(fd, 0);
	const char list[] = "OUI/MA-L\t\tOrganization\r\n"
		"5C-44-3E   (hex)\t\tSkullcandy\r\n"
		"5C443E     (base 16)\t\tSkullcandy\r\n"
		"00-03-93   (hex)\t\tApple, Inc.\r\n"
		"00-00-F0   (hex)\t\tSamsung Electronics Co. Ltd\r\n";
	ASSERT_EQ(write(fd, list, sizeof(list) - 1), (ssize_t)sizeof(list) - 1);
	close(fd);
	EXPECT_EQ(MakerOf("5C:44:3E:00:00:01", path), "Skullcandy");
	EXPECT_EQ(MakerOf("00:03:93:00:00:01", path), "Apple");
	EXPECT_EQ(MakerOf("00:00:F0:00:00:01", path), "Samsung Electronics");
	EXPECT_EQ(MakerOf("12:34:56:00:00:01", path), "");
	EXPECT_EQ(MakerOf("", path), "");
	unlink(path);
	EXPECT_EQ(MakerOf("5C:44:3E:00:00:01", path), "");

	EXPECT_EQ(DescribeDevice("Skullcandy", 0x240418), "Skullcandy headphones");
	EXPECT_EQ(DescribeDevice("Skullcandy", 0), "Skullcandy device");
	EXPECT_EQ(DescribeDevice("", 0x240404), "Headset");
	EXPECT_EQ(DescribeDevice("", 0x000508), "Controller");
	EXPECT_EQ(DescribeDevice("", 0), "");
}


TEST(DeviceNames, OnlyTheFlagRulesOutClassicBluetooth)
{
	const uint8 both[] = { 2, 0x01, 0x02, 3, 0x03, 0x2c, 0xfe };
	const uint8 lowEnergy[] = { 3, 0x03, 0x2c, 0xfe, 2, 0x01, 0x06 };
	EXPECT_FALSE(LowEnergyOnly(both, sizeof(both)));
	EXPECT_TRUE(LowEnergyOnly(lowEnergy, sizeof(lowEnergy)));
	EXPECT_FALSE(LowEnergyOnly(lowEnergy, 6));
	EXPECT_FALSE(LowEnergyOnly(NULL, 0));
}
