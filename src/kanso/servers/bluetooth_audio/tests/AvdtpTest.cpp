#include <gtest/gtest.h>

#include "Avdtp.h"

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <thread>

typedef Avdtp::Bytes Bytes;

namespace {

const Bytes kAll = { 0xff, 0xff, 2, 250 };
const Bytes kHeadset = { 0x3f, 0xff, 2, 53 };
// 48 kHz joint stereo, 16 blocks, 8 bands, loudness.
const Bytes kFormat = { 0x11, 0x15, 2, 53 };

bool
Choose(const Bytes& offered, Bytes* chosen)
{
	*chosen = kFormat;
	return offered == kHeadset;
}


class Link : public testing::Test {
protected:
	void SetUp() override
	{
		ASSERT_EQ(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, fPair), 0);
	}

	void TearDown() override
	{
		if (fHeadset.joinable())
			fHeadset.join();
		close(fPair[0]);
		close(fPair[1]);
	}

	Bytes Read()
	{
		struct pollfd waiting = { fPair[1], POLLIN, 0 };
		uint8 data[512];
		if (poll(&waiting, 1, 2000) != 1)
			return Bytes();
		ssize_t got = recv(fPair[1], data, sizeof(data), 0);
		return got > 0 ? Bytes(data, data + got) : Bytes();
	}

	void Write(const Bytes& packet)
	{
		send(fPair[1], packet.data(), packet.size(), MSG_NOSIGNAL);
	}

	// Expects this question, whatever its label, and answers it.
	void Reply(uint8 signal, const Bytes& body, const Bytes& answer,
		uint8 kind = 2)
	{
		Bytes asked = Read();
		ASSERT_GE(asked.size(), 2u);
		EXPECT_EQ(asked[0] & 0x0f, 0);
		EXPECT_EQ(asked[1], signal);
		EXPECT_EQ(Bytes(asked.begin() + 2, asked.end()), body);
		Bytes packet = { (uint8)((asked[0] & 0xf0) | kind), signal };
		packet.insert(packet.end(), answer.begin(), answer.end());
		Write(packet);
	}

	// What our side answers to a question of the headset.
	Bytes Ask(Avdtp& link, const Bytes& packet)
	{
		Write(packet);
		link.Serve(0);
		return Read();
	}

	int				fPair[2];
	std::thread		fHeadset;
};

}


TEST_F(Link, OpensStartsAndStops) {
	fHeadset = std::thread([this] {
		// A busy input, a microphone, then the one to use.
		Reply(1, {}, { 1 << 2 | 2, 8, 2 << 2, 0, 3 << 2, 8 });
		Reply(12, { 3 << 2 }, { 1, 0, 4, 2, 2, 0, 7, 6, 0, 0, 0x3f, 0xff, 2, 53,
			8, 0 });
		Bytes asked = Read();
		EXPECT_EQ(Bytes(asked.begin() + 2, asked.end()), Bytes({ 3 << 2, 1 << 2,
			1, 0, 7, 6, 0, 0, 0x11, 0x15, 2, 53, 8, 0 }));
		// The delay comes before the answer: 150 ms.
		Write({ 0x50, 13, 1 << 2, 0x05, 0xdc });
		EXPECT_EQ(Read(), Bytes({ 0x52, 13 }));
		Write({ (uint8)(asked[0] | 2), 3 });
		Reply(6, { 3 << 2 }, {});
		Reply(7, { 3 << 2 }, {});
		Reply(9, { 3 << 2 }, {});
		Reply(8, { 3 << 2 }, {});
	});
	Avdtp link(fPair[0], kAll, Choose);
	EXPECT_EQ(link.Open(), B_OK);
	EXPECT_EQ(link.GetState(), Avdtp::kOpen);
	EXPECT_EQ(link.Format(), kFormat);
	EXPECT_EQ(link.Delay(), 150000);
	EXPECT_EQ(link.Start(), B_OK);
	EXPECT_EQ(link.GetState(), Avdtp::kStreaming);
	EXPECT_EQ(link.Suspend(), B_OK);
	EXPECT_EQ(link.GetState(), Avdtp::kOpen);
	link.Close();
	EXPECT_EQ(link.GetState(), Avdtp::kIdle);
}


TEST_F(Link, OldHeadsetAndAnswersInParts) {
	fHeadset = std::thread([this] {
		Reply(1, {}, { 1 << 2, 8 });
		// Does not know the newer question.
		Reply(12, { 1 << 2 }, {}, 1);
		Bytes asked = Read();
		EXPECT_EQ(asked[1], 2);
		uint8 label = asked[0] & 0xf0;
		Write({ (uint8)(label | 1 << 2 | 2), 3, 2, 1, 0, 7 });
		Write({ (uint8)(label | 2 << 2 | 2), 6, 0, 0, 0x3f });
		Write({ (uint8)(label | 3 << 2 | 2), 0xff, 2, 53 });
		asked = Read();
		EXPECT_EQ(asked[1], 3);
		Write({ (uint8)(asked[0] | 2), 3 });
		Reply(6, { 1 << 2 }, {});
	});
	Avdtp link(fPair[0], kAll, Choose);
	EXPECT_EQ(link.Open(), B_OK);
	EXPECT_EQ(link.GetState(), Avdtp::kOpen);
}


TEST_F(Link, NothingToPlayOn) {
	fHeadset = std::thread([this] {
		Reply(1, {}, { 1 << 2, 8 });
		// Only another codec, then damaged data would be next.
		Reply(12, { 1 << 2 }, { 1, 0, 7, 8, 0, 2, 1, 2, 3, 4, 5, 6 });
	});
	Avdtp link(fPair[0], kAll, Choose);
	EXPECT_EQ(link.Open(), B_NOT_SUPPORTED);
	EXPECT_EQ(link.GetState(), Avdtp::kIdle);
}


TEST_F(Link, HeadsetSetsItUp) {
	Avdtp link(fPair[0], kAll, Choose);
	EXPECT_EQ(Ask(link, { 0x10, 1 }), Bytes({ 0x12, 1, 1 << 2, 0 }));
	EXPECT_EQ(Ask(link, { 0x20, 2, 1 << 2 }),
		Bytes({ 0x22, 2, 1, 0, 7, 6, 0, 0, 0xff, 0xff, 2, 250 }));
	EXPECT_EQ(Ask(link, { 0x30, 3, 1 << 2, 5 << 2, 1, 0, 7, 6, 0, 0, 0x11, 0x15,
		2, 53 }), Bytes({ 0x32, 3 }));
	EXPECT_EQ(link.GetState(), Avdtp::kConfigured);
	EXPECT_EQ(link.Format(), kFormat);
	// Taken now.
	EXPECT_EQ(Ask(link, { 0x40, 1 }), Bytes({ 0x42, 1, 1 << 2 | 2, 0 }));
	EXPECT_EQ(Ask(link, { 0x50, 7, 1 << 2 }), Bytes({ 0x53, 7, 1 << 2, 0x31 }));
	EXPECT_EQ(Ask(link, { 0x60, 6, 1 << 2 }), Bytes({ 0x62, 6 }));
	EXPECT_EQ(Ask(link, { 0x70, 7, 1 << 2 }), Bytes({ 0x72, 7 }));
	EXPECT_EQ(link.GetState(), Avdtp::kStreaming);
	fHeadset = std::thread([this] { Reply(9, { 5 << 2 }, {}); });
	EXPECT_EQ(link.Suspend(), B_OK);
	EXPECT_EQ(Ask(link, { (uint8)0x80, 10, 1 << 2 }), Bytes({ 0x82, 10 }));
	EXPECT_EQ(link.GetState(), Avdtp::kIdle);
}


TEST_F(Link, BothStartAtOnce) {
	Avdtp link(fPair[0], kAll, Choose);
	Ask(link, { 0x30, 3, 1 << 2, 5 << 2, 7, 6, 0, 0, 0x11, 0x15, 2, 53 });
	Ask(link, { 0x60, 6, 1 << 2 });
	fHeadset = std::thread([this] {
		Bytes asked = Read();
		Write({ 0x70, 7, 1 << 2 });
		EXPECT_EQ(Read(), Bytes({ 0x72, 7 }));
		Write({ (uint8)(asked[0] | 3), 7, 5 << 2, 0x31 });
	});
	EXPECT_EQ(link.Start(), B_OK);
	EXPECT_EQ(link.GetState(), Avdtp::kStreaming);
}


TEST_F(Link, RefusesNonsense) {
	Avdtp link(fPair[0], kAll, Choose);
	EXPECT_EQ(Ask(link, { 0x10, 2 }), Bytes({ 0x13, 2, 0x11 }));
	EXPECT_EQ(Ask(link, { 0x10, 2, 9 << 2 }), Bytes({ 0x13, 2, 0x12 }));
	// Cut short, two sample rates at once, and no such question.
	EXPECT_EQ(Ask(link, { 0x10, 3, 1 << 2, 5 << 2, 7, 6, 0 }),
		Bytes({ 0x13, 3, 0, 0x11 }));
	EXPECT_EQ(Ask(link, { 0x10, 3, 1 << 2, 5 << 2, 7, 6, 0, 0, 0x31, 0x15, 2,
		53 }), Bytes({ 0x13, 3, 7, 0x18 }));
	EXPECT_EQ(Ask(link, { 0x10, 0x3f }), Bytes({ 0x11, 0x3f }));
	EXPECT_EQ(link.GetState(), Avdtp::kIdle);
	EXPECT_EQ(link.Start(), B_NOT_ALLOWED);
}


TEST_F(Link, SurvivesRandomPackets) {
	Avdtp link(fPair[0], kAll, Choose);
	srand(1);
	for (int i = 0; i < 20000; i++) {
		Bytes packet(1 + rand() % 24);
		for (uint8& byte : packet)
			byte = rand() % 3 == 0 ? rand() : rand() % 16;
		Write(packet);
		link.Serve(0);
		uint8 data[64];
		while (recv(fPair[1], data, sizeof(data), MSG_DONTWAIT) > 0) {}
	}
	EXPECT_NE(link.GetState(), Avdtp::kGone);
}


TEST_F(Link, HangUp) {
	Avdtp link(fPair[0], kAll, Choose);
	shutdown(fPair[1], SHUT_RDWR);
	EXPECT_EQ(link.Serve(1000), Avdtp::kGone);
	EXPECT_EQ(link.Open(), B_IO_ERROR);
}
