// Runs on the build PC and in the guest. Exits 1 on the first wrong answer.
#include <PrinterFinder.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(condition) \
	if (!(condition)) { \
		fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
		return 1; \
	}

namespace {

std::string
Name(const std::string& instance, const char* type)
{
	std::string out;
	if (!instance.empty())
		out = std::string(1, (char)instance.size()) + instance;
	for (const char* at = type; *at != '\0';) {
		size_t length = strcspn(at, ".");
		out += (char)length;
		out.append(at, length);
		at += length + (at[length] == '.' ? 1 : 0);
	}
	return out + std::string(1, '\0');
}


std::string
Record(const std::string& name, int type, const std::string& body)
{
	std::string out = name;
	const char head[] = {0, (char)type, 0, 1, 0, 0, 0, 120,
		(char)(body.size() >> 8), (char)body.size()};
	return out + std::string(head, sizeof(head)) + body;
}


std::string
Announce(const std::string& instance, const char* type, int port,
	const std::vector<std::string>& text, int host)
{
	std::string hostName = Name("", host == 1 ? "a.local" : "b.local");
	const char ports[] = {0, 0, 0, 0, (char)(port >> 8), (char)port};
	const char ip[] = {10, 0, 0, (char)host};
	std::string values;
	for (const std::string& value : text)
		values += std::string(1, (char)value.size()) + value;
	std::string packet(12, '\0');
	packet[2] = (char)0x84;
	packet[7] = 3;
	return packet + Record(Name(instance, type), 33,
			std::string(ports, sizeof(ports)) + hostName)
		+ Record(Name(instance, type), 16, values)
		+ Record(hostName, 1, std::string(ip, sizeof(ip)));
}


void
Read(PrinterFinder& finder, const std::string& packet)
{
	finder.Read((const unsigned char*)packet.data(), packet.size());
}

}  // namespace


int
main()
{
	const std::vector<std::string> modern = {"rp=ipp/print",
		"ty=Brother HL-L2350DW series", "UUID=abc", "Color=F",
		"pdl=application/octet-stream,image/urf,image/pwg-raster"};
	PrinterFinder finder;
	Read(finder, Announce("Brother HL-2.1", "_ipp._tcp.local", 631, modern, 1));
	Read(finder, Announce("Brother HL-2.1", "_pdl-datastream._tcp.local", 9100,
		modern, 1));
	Read(finder, Announce("Brother HL-2.1", "_ipps._tcp.local", 443, modern,
		1));
	// An older one, without AirPrint and without an id.
	const std::vector<std::string> old = {"ty=Brother HL-2270DW series",
		"usb_MFG=Brother", "usb_MDL=HL-2270DW series", "usb_CMD=PJL,HBP$(x)`;",
		"pdl=application/vnd.brother-hbp"};
	Read(finder, Announce("Old", "_ipp._tcp.local", 631, old, 2));
	Read(finder, Announce("Old", "_pdl-datastream._tcp.local", 9100, old, 2));
	std::vector<FoundPrinter> found = finder.Printers();
	CHECK(found.size() == 2);
	CHECK(found[0].uri == "ipps://10.0.0.1:443/ipp/print"
		&& found[0].driverless && !found[0].color
		&& found[0].name == "Brother HL-2.1");
	CHECK(found[1].uri == "socket://10.0.0.2:9100" && !found[1].driverless);
	CHECK(found[1].deviceId
		== "MFG:Brother;MDL:HL-2270DW series;CMD:PJL,HBP(x);");

	// The same printer on a cable.
	char folder[] = "/tmp/finder-XXXXXX";
	CHECK(mkdtemp(folder) != NULL);
	std::string path = std::string(folder) + "/60000";
	FILE* file = fopen(path.c_str(), "w");
	fputs("port=60000\nname=Brother HL-L2350DW series (USB)\n"
		"txt=rp=ipp/print\ntxt=ty=Brother HL-L2350DW series\ntxt=UUID=ABC\n"
		"txt=Color=F\ntxt=pdl=image/urf\n", file);
	fclose(file);
	std::string hidden = std::string(folder) + "/.60001";
	fclose(fopen(hidden.c_str(), "w"));
	std::vector<FoundPrinter> cable = PrinterFinder::ReadCable(folder);
	unlink(path.c_str());
	unlink(hidden.c_str());
	rmdir(folder);
	CHECK(cable.size() == 1 && cable[0].cable && cable[0].driverless);
	CHECK(cable[0].name == "Brother HL-L2350DW series"
		&& cable[0].uri == "ipp://localhost:60000/ipp/print");
	found.insert(found.end(), cable.begin(), cable.end());
	found = PrinterFinder::Merge(found);
	CHECK(found.size() == 2 && found[0].cable);

	// One that needs a driver over USB, and has none of the network's id.
	FoundPrinter wired = cable[0];
	wired.name = "Brother HL-1 series";
	wired.uuid.clear();
	wired.uri = "usb://Brother/HL-1%20series?serial=A1";
	wired.driverless = false;
	FoundPrinter network = wired;
	network.name = "Brother HL-1 series [3c2af4000001]";
	network.uuid = "u1";
	network.uri = "ipp://10.0.0.9:631/ipp/print";
	network.cable = false;
	network.driverless = true;
	std::vector<FoundPrinter> one = PrinterFinder::Merge({wired, network});
	CHECK(one.size() == 1 && one[0].uri == network.uri);
	network.driverless = false;
	network.uri = "socket://10.0.0.9:9100";
	one = PrinterFinder::Merge({wired, network});
	CHECK(one.size() == 1 && one[0].uri == wired.uri);
	FoundPrinter twin = network;
	twin.name = "Brother HL-1 series [3c2af4000002]";
	twin.uuid = "u2";
	CHECK(PrinterFinder::Merge({network, twin}).size() == 2);
	CHECK(PrinterFinder::ReadCable("/nonexistent").empty());

	// Damaged packets must not be read past their end.
	std::string packet = Announce("Brother", "_ipp._tcp.local", 631, modern, 1);
	srand(1);
	for (int i = 0; i < 100000; i++) {
		std::string bad = packet;
		for (int n = 1 + rand() % 6; n > 0; n--)
			bad[rand() % bad.size()] = (char)rand();
		size_t size = rand() % bad.size() + 1;
		unsigned char* exact = (unsigned char*)malloc(size);
		memcpy(exact, bad.data(), size);
		PrinterFinder other;
		other.Read(exact, size);
		other.Printers();
		free(exact);
	}
	puts("printer finder OK");
	return 0;
}
