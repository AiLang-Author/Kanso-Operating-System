#include "PrinterNames.h"

#include <string.h>

std::string
QueueName(const std::string& printer, const std::set<std::string>& taken)
{
	std::string name;
	for (unsigned char c : printer) {
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '-')
			name += c;
		else if (!name.empty() && name.back() != '_')
			name += '_';
		if (name.size() == 40)
			break;
	}
	while (!name.empty() && (name.back() == '_' || name.back() == '-'))
		name.pop_back();
	// lpadmin would read a leading - as an option.
	size_t start = name.find_first_not_of("-_");
	name = start == std::string::npos ? "Printer" : name.substr(start);

	std::string unique = name;
	for (int n = 2; taken.count(unique) != 0; n++)
		unique = name + "-" + std::to_string(n);
	return unique;
}


std::string
OneLine(const std::string& text, size_t most)
{
	std::string line;
	for (unsigned char c : text)
		line += c < 0x20 || c == 0x7f ? ' ' : (char)c;
	if (line.size() > most) {
		while (most > 0 && ((unsigned char)line[most] & 0xc0) == 0x80)
			most--;
		line.resize(most);
	}
	size_t end = line.find_last_not_of(' ');
	line.resize(end == std::string::npos ? 0 : end + 1);
	size_t start = line.find_first_not_of(' ');
	return start == std::string::npos ? line : line.substr(start);
}


std::string
PlainReason(const std::vector<std::string>& reasons, bool* trouble)
{
	// The first match wins, so what stops printing comes before warnings.
	static const struct {
		const char* start;
		const char* text;
		bool stops;
	} kTexts[] = {
		{"offline", "The printer is not answering. Is it switched on?", true},
		{"shutdown", "The printer is switched off.", true},
		{"timed-out", "The printer is not answering. Is it switched on?", true},
		{"media-jam", "Paper is jammed in the printer.", true},
		{"cover-open", "A cover on the printer is open.", true},
		{"door-open", "A door on the printer is open.", true},
		{"interlock-open", "A cover on the printer is open.", true},
		{"media-empty", "The printer is out of paper.", true},
		{"media-needed", "The printer needs paper.", true},
		{"input-tray-missing", "The paper tray is missing.", true},
		{"output-area-full",
			"Take the printed pages out of the printer.", true},
		{"toner-empty", "The printer is out of toner.", true},
		{"marker-supply-empty", "The printer is out of ink or toner.", true},
		{"paused", "The printer is paused.", true},
		{"toner-low", "The toner is running low.", false},
		{"marker-supply-low", "The ink or toner is running low.", false},
		{"marker-waste-full", "The waste toner box is full.", false},
		{"media-low", "The paper is running low.", false},
		{"connecting-to-device", "Connecting to the printer.", false},
	};
	for (const auto& entry : kTexts) {
		for (const std::string& reason : reasons) {
			if (reason.compare(0, strlen(entry.start), entry.start) == 0) {
				*trouble = entry.stops;
				return entry.text;
			}
		}
	}
	*trouble = false;
	return "";
}


bool
SaysUnreachable(const std::string& message)
{
	// The texts of the ipp backend.
	static const char* const kTexts[] = {"may not exist", "is unavailable",
		"not responding", "unreachable", "Unable to locate printer",
		"Unable to connect"};
	for (const char* text : kTexts) {
		if (message.find(text) != std::string::npos)
			return true;
	}
	return false;
}
