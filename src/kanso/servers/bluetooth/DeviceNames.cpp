#include "DeviceNames.h"

#include <ctype.h>
#include <string.h>

#include <fstream>


const char* const kMakerList = "/usr/share/hwdata/oui.txt";


namespace {

const char* const kCompanyWords[] = { "inc", "inc.", "ltd", "ltd.", "co", "co.",
	"corp", "corp.", "corporation", "limited", "llc", "gmbh", "company" };


// "Apple, Inc." is Apple to everybody.
std::string
ShortName(std::string name)
{
	size_t cut = name.find_first_of(",(");
	if (cut != std::string::npos)
		name.resize(cut);
	for (;;) {
		while (!name.empty() && isspace((unsigned char)name.back()))
			name.pop_back();
		size_t space = name.rfind(' ');
		if (space == std::string::npos)
			return name;
		bool company = false;
		for (const char* word : kCompanyWords)
			company |= strcasecmp(name.c_str() + space + 1, word) == 0;
		if (!company)
			return name;
		name.resize(space);
	}
}


const char*
KindOf(uint32 deviceClass)
{
	uint32 minor = deviceClass >> 2 & 0x3f;
	switch (deviceClass >> 8 & 0x1f) {
		case 1:
			return "computer";
		case 2:
			return "phone";
		case 4:
			if (minor == 1 || minor == 2)
				return "headset";
			if (minor == 6)
				return "headphones";
			return minor == 5 || minor == 7 ? "speaker" : "sound device";
		case 5:
			if ((minor & 0x0f) == 1 || (minor & 0x0f) == 2)
				return "controller";
			if ((minor & 0x30) == 0x10)
				return "keyboard";
			return (minor & 0x30) == 0x20 ? "mouse" : "input device";
		default:
			return NULL;
	}
}

}


std::string
MakerOf(const char* address, const char* list)
{
	// 5C:44:3E:00:00:01 is under "5C-44-3E   (hex)\t\tSkullcandy".
	if (address == NULL || strlen(address) != 17)
		return "";
	std::string prefix(address, 8);
	prefix[2] = prefix[5] = '-';
	std::ifstream file(list);
	std::string line;
	while (std::getline(file, line)) {
		if (line.compare(0, 8, prefix) != 0)
			continue;
		size_t name = line.find("(hex)");
		if (name == std::string::npos)
			continue;
		name = line.find_first_not_of(" \t", name + 5);
		return name == std::string::npos ? "" : ShortName(line.substr(name));
	}
	return "";
}


std::string
DescribeDevice(const std::string& maker, uint32 deviceClass)
{
	const char* kind = KindOf(deviceClass);
	if (!maker.empty())
		return maker + " " + (kind != NULL ? kind : "device");
	if (kind == NULL)
		return "";
	std::string text(kind);
	text[0] = (char)toupper((unsigned char)text[0]);
	return text;
}


bool
LowEnergyOnly(const uint8* eir, uint16 length)
{
	const uint8 kFlags = 0x01;
	const uint8 kNoClassic = 0x04;
	for (uint16 i = 0; i + 1 < length; i = (uint16)(i + 1 + eir[i])) {
		if (eir[i] == 0 || i + 1 + eir[i] > length)
			break;
		if (eir[i + 1] == kFlags && eir[i] >= 2)
			return (eir[i + 2] & kNoClassic) != 0;
	}
	return false;
}
