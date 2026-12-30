#include "ObexPush.h"
#include "ObexReceiver.h"
#include "SdpRecord.h"

#include <atomic>
#include <cstring>
#include <thread>

#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace Bluetooth;

namespace {

// The receiving phone: answers each packet and keeps what was sent.
struct Phone {
	int					fd;
	int					mtu = 1024;
	uint8				putAnswer = 0xa0;
	size_t				hangUpAfter = (size_t)-1;
	std::string			body;
	std::vector<uint8>	name;
	uint32				length = 0;
	int					whole = 0;
	int					largest = 0;
	bool				disconnected = false;

	bool All(uint8* data, size_t size)
	{
		while (size > 0) {
			ssize_t got = recv(fd, data, size, 0);
			if (got <= 0)
				return false;
			data += got;
			size -= got;
		}
		return true;
	}

	void Headers(const uint8* at, const uint8* end)
	{
		while (at < end) {
			uint8 id = *at;
			if ((id & 0xc0) == 0xc0) {
				if (id == 0xc3)
					length = at[1] << 24 | at[2] << 16 | at[3] << 8 | at[4];
				at += 5;
				continue;
			}
			ASSERT_LT(id, 0x80);
			size_t size = at[1] << 8 | at[2];
			ASSERT_GE(size, 3u);
			ASSERT_LE(at + size, end);
			if (id == 0x01)
				name.assign(at + 3, at + size);
			else if (id == 0x48 || id == 0x49)
				body.append((const char*)at + 3, size - 3);
			at += size;
		}
	}

	void Run()
	{
		std::vector<uint8> packet(65536);
		while (All(packet.data(), 3)) {
			int size = packet[1] << 8 | packet[2];
			largest = std::max(largest, size);
			if (size < 3 || !All(packet.data() + 3, size - 3))
				break;
			uint8 command = packet[0];
			if (command == 0x80) {
				const uint8 answer[] = { 0xa0, 0, 7, 0x10, 0,
					(uint8)(mtu >> 8), (uint8)mtu };
				send(fd, answer, sizeof(answer), MSG_NOSIGNAL);
				continue;
			}
			Headers(packet.data() + 3, packet.data() + size);
			if (body.size() > hangUpAfter)
				break;
			uint8 code = 0x90;
			if (command == 0x82) {
				code = putAnswer;
				whole++;
			} else if (command == 0x81) {
				code = 0xa0;
				disconnected = true;
			} else if (putAnswer != 0xa0)
				code = putAnswer;
			const uint8 answer[] = { code, 0, 3 };
			send(fd, answer, sizeof(answer), MSG_NOSIGNAL);
		}
		close(fd);
	}
};


struct Link {
	Phone				phone;
	std::thread			thread;
	std::atomic<bool>	cancel{false};
	int					mine;

	void Start()
	{
		int ends[2];
		ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, ends), 0);
		mine = ends[0];
		phone.fd = ends[1];
		thread = std::thread(&Phone::Run, &phone);
	}
	std::function<bool()> Canceled() { return [this] { return cancel.load(); }; }
};


std::function<ssize_t(uint8*, size_t)>
Reader(const std::string& text, size_t* at)
{
	return [&text, at](uint8* out, size_t room) -> ssize_t {
		size_t count = std::min(room, text.size() - *at);
		memcpy(out, text.data() + *at, count);
		*at += count;
		return count;
	};
}


std::string
Pattern(size_t size)
{
	std::string text(size, 0);
	uint32 x = 1;
	for (char& c : text)
		c = (char)((x = x * 1103515245 + 12345) >> 16);
	return text;
}

}


TEST(ObexPush, SendsFilesWhole) {
	for (int mtu : { 255, 1024, 32767, 65535 }) {
		Link link;
		link.phone.mtu = mtu;
		link.Start();
		std::string big = Pattern(300001);
		std::string none;
		{
			ObexPush push(link.mine, link.Canceled());
			ASSERT_EQ(push.Connect(), ObexPush::kSuccess);
			size_t at = 0;
			EXPECT_EQ(push.Put("Ra\xc3\xadz.bin", big.size(), Reader(big, &at)),
				ObexPush::kSuccess);
			at = 0;
			EXPECT_EQ(push.Put("empty", 0, Reader(none, &at)),
				ObexPush::kSuccess);
			push.Disconnect();
		}
		link.thread.join();
		EXPECT_EQ(link.phone.body, big) << mtu;
		EXPECT_EQ(link.phone.whole, 2);
		EXPECT_LE(link.phone.largest, mtu);
		EXPECT_TRUE(link.phone.disconnected);
		EXPECT_EQ(link.phone.name, ObexName("empty"));
	}
}


TEST(ObexPush, ReportsARefusal) {
	Link link;
	link.phone.putAnswer = 0xc3;
	link.Start();
	std::string text = Pattern(100000);
	{
		ObexPush push(link.mine, link.Canceled());
		ASSERT_EQ(push.Connect(), ObexPush::kSuccess);
		size_t at = 0;
		EXPECT_EQ(push.Put("a", text.size(), Reader(text, &at)), 0x43);
	}
	link.thread.join();
}


TEST(ObexPush, LostLinkIsAnError) {
	Link link;
	link.phone.hangUpAfter = 20000;
	link.Start();
	std::string text = Pattern(300000);
	{
		ObexPush push(link.mine, link.Canceled());
		ASSERT_EQ(push.Connect(), ObexPush::kSuccess);
		size_t at = 0;
		EXPECT_EQ(push.Put("a", text.size(), Reader(text, &at)), -1);
	}
	link.thread.join();
}


TEST(ObexPush, HalfAFileIsNeverFinished) {
	Link link;
	link.Start();
	{
		ObexPush push(link.mine, link.Canceled());
		ASSERT_EQ(push.Connect(), ObexPush::kSuccess);
		int calls = 0;
		EXPECT_EQ(push.Put("a", 100000, [&](uint8* out, size_t) -> ssize_t {
			memset(out, 1, 10);
			return ++calls < 3 ? 10 : -1;
		}), -1);
	}
	link.thread.join();
	EXPECT_EQ(link.phone.whole, 0);
}


TEST(ObexPush, CancelStopsSoon) {
	Link link;
	link.Start();
	std::string text = Pattern(300000);
	{
		ObexPush push(link.mine, link.Canceled());
		ASSERT_EQ(push.Connect(), ObexPush::kSuccess);
		EXPECT_EQ(push.Put("a", 300000, [&](uint8* out, size_t) -> ssize_t {
			link.cancel = true;
			memset(out, 1, 10);
			return 10;
		}), -1);
	}
	link.thread.join();
	EXPECT_EQ(link.phone.whole, 0);
}


TEST(ObexPush, NamesAreBigEndianUtf16) {
	EXPECT_EQ(ObexName("a\xc3\xa9\xf0\x9f\x98\x80"), (std::vector<uint8>{
		0, 'a', 0, 0xe9, 0xd8, 0x3d, 0xde, 0x00, 0, 0 }));
	EXPECT_EQ(ObexName("\xff\xc3"), (std::vector<uint8>{ 0, '_', 0, '_', 0, 0 }));
}


// What an Android phone sends for object push.
TEST(SdpRecord, FindsTheFileChannel) {
	const std::vector<uint8> lists = {
		0x35, 0x1c, 0x35, 0x1a,
		0x09, 0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x05,
		0x09, 0x00, 0x04, 0x35, 0x0d, 0x35, 0x03, 0x19, 0x01, 0x00,
		0x35, 0x05, 0x19, 0x00, 0x03, 0x08, 0x0c, 0x00
	};
	EXPECT_EQ(SdpRfcommChannel(lists), 12);
	for (size_t size = 0; size < 28; size++) {
		std::vector<uint8> cut(lists.begin(), lists.begin() + size);
		cut.shrink_to_fit();
		EXPECT_EQ(SdpRfcommChannel(cut), 0) << size;
	}
	EXPECT_FALSE(SdpHasRecord({ 0x35, 0x00 }));
}


namespace {

struct Sink : ObexSink {
	std::vector<std::pair<std::string, std::string>> files;
	std::string	name, data;
	uint32		size = 0;
	size_t		room = (size_t)-1;
	bool		refuse = false;
	int			broken = 0;

	bool Begin(const std::string& called, uint32 length) override
	{
		name = called;
		size = length;
		data.clear();
		return !refuse;
	}
	bool Write(const uint8* from, size_t count) override
	{
		if (data.size() + count > room)
			return false;
		data.append((const char*)from, count);
		return true;
	}
	bool End(bool whole) override
	{
		if (whole)
			files.emplace_back(name, data);
		else
			broken++;
		return true;
	}
};


// A phone that sends, packet by packet, without openobex.
struct Sender {
	int		fd;
	std::vector<uint8> reply;

	int Ask(uint8 command, std::vector<uint8> rest)
	{
		size_t size = rest.size() + 3;
		std::vector<uint8> packet = { command, (uint8)(size >> 8), (uint8)size };
		packet.insert(packet.end(), rest.begin(), rest.end());
		if (send(fd, packet.data(), size, MSG_NOSIGNAL) != (ssize_t)size)
			return -1;
		reply.resize(3);
		if (recv(fd, reply.data(), 3, MSG_WAITALL) != 3)
			return -1;
		size_t left = (reply[1] << 8 | reply[2]) - 3;
		reply.resize(3 + left);
		if (left > 0
			&& recv(fd, reply.data() + 3, left, MSG_WAITALL) != (ssize_t)left)
			return -1;
		return reply[0];
	}
	int Hello() { return Ask(0x80, { 0x10, 0, 0x04, 0 }); }

	static void Bytes(std::vector<uint8>* out, uint8 id, const void* data,
		size_t size)
	{
		out->push_back(id);
		out->push_back((uint8)((size + 3) >> 8));
		out->push_back((uint8)(size + 3));
		out->insert(out->end(), (const uint8*)data, (const uint8*)data + size);
	}
	static std::vector<uint8> Start(const char* name, uint32 length)
	{
		std::vector<uint8> out;
		std::vector<uint8> wide = ObexName(name);
		Bytes(&out, 0x01, wide.data(), wide.size());
		for (uint8 b : { 0xc3, (int)(length >> 24), (int)(length >> 16 & 255),
				(int)(length >> 8 & 255), (int)(length & 255) })
			out.push_back(b);
		return out;
	}
	int File(const char* name, const std::string& data, size_t piece = 900)
	{
		std::vector<uint8> packet = Start(name, data.size());
		size_t at = 0;
		for (;;) {
			size_t count = std::min(piece, data.size() - at);
			bool last = at + count == data.size();
			Bytes(&packet, last ? 0x49 : 0x48, data.data() + at, count);
			at += count;
			int code = Ask(last ? 0x82 : 0x02, packet);
			if (last || code != 0x90)
				return code;
			packet.clear();
		}
	}
};


struct Receiving {
	Sink				sink;
	Sender				phone;
	std::thread			thread;

	Receiving()
	{
		int ends[2];
		EXPECT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, ends), 0);
		phone.fd = ends[1];
		int mine = ends[0];
		thread = std::thread([this, mine] {
			ObexReceiver receiver(mine, &sink, [] { return false; });
			receiver.Run();
		});
	}
	void HangUp()
	{
		close(phone.fd);
		thread.join();
	}
};

}


TEST(ObexReceiver, TakesFilesWhole) {
	Receiving link;
	std::string big = Pattern(200001);
	ASSERT_EQ(link.phone.Hello(), 0xa0);
	ASSERT_GE(link.phone.reply.size(), 7u);
	EXPECT_EQ(link.phone.File("Ra\xc3\xadz.jpg", big), 0xa0);
	EXPECT_EQ(link.phone.File("small", "hi"), 0xa0);
	EXPECT_EQ(link.phone.File("empty", ""), 0xa0);
	EXPECT_EQ(link.phone.Ask(0x81, {}), 0xa0);
	link.HangUp();
	ASSERT_EQ(link.sink.files.size(), 3u);
	EXPECT_EQ(link.sink.files[0].first, "Ra\xc3\xadz.jpg");
	EXPECT_TRUE(link.sink.files[0].second == big);
	EXPECT_EQ(link.sink.files[1].second, "hi");
	EXPECT_EQ(link.sink.files[2].first, "empty");
	EXPECT_EQ(link.sink.broken, 0);
}


TEST(ObexReceiver, HalfAFileIsNotKept) {
	Receiving link;
	ASSERT_EQ(link.phone.Hello(), 0xa0);
	std::vector<uint8> packet = Sender::Start("a", 100000);
	std::string some = Pattern(800);
	Sender::Bytes(&packet, 0x48, some.data(), some.size());
	EXPECT_EQ(link.phone.Ask(0x02, packet), 0x90);
	link.HangUp();
	EXPECT_TRUE(link.sink.files.empty());
	EXPECT_EQ(link.sink.broken, 1);
}


TEST(ObexReceiver, ShorterThanPromisedIsNotKept) {
	Receiving link;
	ASSERT_EQ(link.phone.Hello(), 0xa0);
	std::vector<uint8> packet = Sender::Start("a", 100000);
	Sender::Bytes(&packet, 0x49, "short", 5);
	EXPECT_NE(link.phone.Ask(0x82, packet), 0xa0);
	link.HangUp();
	EXPECT_TRUE(link.sink.files.empty());
}


TEST(ObexReceiver, RefusesAndReportsAFullDisk) {
	Receiving full;
	full.sink.room = 5000;
	ASSERT_EQ(full.phone.Hello(), 0xa0);
	int code = full.phone.File("a", Pattern(50000));
	EXPECT_GE(code, 0xc0);
	full.HangUp();
	EXPECT_TRUE(full.sink.files.empty());

	Receiving refused;
	refused.sink.refuse = true;
	ASSERT_EQ(refused.phone.Hello(), 0xa0);
	EXPECT_GE(refused.phone.File("a", Pattern(5000)), 0xc0);
	refused.HangUp();
	EXPECT_TRUE(refused.sink.files.empty());
}


TEST(ObexReceiver, SurvivesGarbage) {
	uint32 x = 7;
	for (int round = 0; round < 3000; round++) {
		int ends[2];
		ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, ends), 0);
		Sink sink;
		std::vector<uint8> packet = Sender::Start("a", 50);
		Sender::Bytes(&packet, 0x49, Pattern(50).data(), 50);
		size_t size = packet.size() + 3;
		packet.insert(packet.begin(), { 0x82, (uint8)(size >> 8), (uint8)size });
		for (int i = 0; i < 3; i++) {
			x = x * 1103515245 + 12345;
			packet[(x >> 8) % packet.size()] = (x & 64) ? (uint8)(x >> 28)
				: (uint8)(x >> 20);
		}
		send(ends[1], packet.data(), packet.size(), MSG_NOSIGNAL);
		shutdown(ends[1], SHUT_WR);
		ObexReceiver receiver(ends[0], &sink, [] { return false; });
		receiver.Run();
		close(ends[1]);
	}
}


TEST(ObexReceiver, NamesStayInTheirFolder) {
	auto safe = [](const char* name) {
		std::vector<uint8> wide = ObexName(name);
		return SafeFileName(wide.data(), wide.size());
	};
	EXPECT_EQ(safe("../../etc/passwd"), "passwd");
	EXPECT_EQ(safe("C:\\x\\photo.jpg"), "photo.jpg");
	EXPECT_EQ(safe(".."), "Received file");
	EXPECT_EQ(safe("a/"), "Received file");
	EXPECT_EQ(safe(".profile"), "profile");
	EXPECT_EQ(safe("a\nb"), "a_b");
	EXPECT_EQ(safe("\xf0\x9f\x98\x80.png"), "\xf0\x9f\x98\x80.png");
	EXPECT_LE(safe((std::string(900, 'x') + ".jpeg").c_str()).size(), 200u);
	EXPECT_EQ(SafeFileName(NULL, 0), "Received file");
	EXPECT_EQ(SafeFileName(std::string("../My/Phone\n")), "_My_Phone_");
}
