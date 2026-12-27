#include "UsbPrinters.h"

#include <dirent.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

namespace {

const unsigned char kInterface = 4;
const unsigned char kPrinterClass = 7;
const unsigned char kIppProtocol = 4;


std::string
ReadFile(const std::string& path)
{
	std::string text;
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return text;
	char buffer[4096];
	ssize_t size;
	while ((size = read(fd, buffer, sizeof(buffer))) > 0
		&& text.size() < 65536)
		text.append(buffer, size);
	close(fd);
	return text;
}


std::string
ReadLine(const std::string& path)
{
	std::string text = ReadFile(path);
	text.resize(strcspn(text.c_str(), "\n"));
	return text;
}


// Counts the interfaces in the raw descriptors. The interface folders beside
// them only show what is selected now, and many printers offer IPP as the
// second choice of an interface.
void
CountInterfaces(const std::string& descriptors, int* printer, int* ipp)
{
	*printer = 0;
	*ipp = 0;
	for (size_t at = 0; at + 2 <= descriptors.size();) {
		const unsigned char* data
			= (const unsigned char*)descriptors.data() + at;
		size_t length = data[0];
		if (length < 2 || at + length > descriptors.size())
			return;
		if (data[1] == kInterface && length >= 9 && data[5] == kPrinterClass
			&& data[6] == 1) {
			(*printer)++;
			if (data[7] == kIppProtocol)
				(*ipp)++;
		}
		at += length;
	}
}

}  // namespace


std::vector<UsbPrinter>
FindUsbPrinters(const char* folder)
{
	std::vector<UsbPrinter> printers;
	DIR* directory = opendir(folder);
	if (directory == NULL)
		return printers;
	while (struct dirent* entry = readdir(directory)) {
		// "1-2:1.0" is an interface of "1-2".
		if (entry->d_name[0] == '.' || strchr(entry->d_name, ':') != NULL)
			continue;
		std::string path = std::string(folder) + "/" + entry->d_name;
		int printer;
		int ipp;
		CountInterfaces(ReadFile(path + "/descriptors"), &printer, &ipp);
		if (printer == 0)
			continue;
		UsbPrinter found;
		found.device = entry->d_name;
		found.serial = ReadLine(path + "/serial");
		std::string maker = ReadLine(path + "/manufacturer");
		found.name = ReadLine(path + "/product");
		if (found.name.empty())
			found.name = maker.empty() ? "USB printer" : maker + " printer";
		else if (!maker.empty()
			&& strncasecmp(found.name.c_str(), maker.c_str(), maker.size())
				!= 0)
			found.name = maker + " " + found.name;
		// ipp-usb needs two: one alone is too slow for the web pages the
		// standard asks for, and ipp-usb leaves such a printer alone.
		found.driverless = ipp >= 2;
		printers.push_back(found);
	}
	closedir(directory);
	return printers;
}
