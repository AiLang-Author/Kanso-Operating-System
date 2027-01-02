#include "linux/Wpa.h"

#include <algorithm>
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <Message.h>
#include <NetServer.h>
#include <String.h>

#include "linux/NetServerClient.h"


namespace kanso {

static std::string
ControlDirectory()
{
	const char* override = getenv("KANSO_WPA_CTRL_DIR");
	if (override != NULL && override[0] != '\0')
		return override;
	return "/var/run/wpa_supplicant";
}


static std::string
ControlPath(const char* name)
{
	return ControlDirectory() + "/" + (name == NULL ? "" : name);
}


bool
SysfsWireless(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	std::string wireless = std::string("/sys/class/net/") + name + "/wireless";
	std::string phy = std::string("/sys/class/net/") + name + "/phy80211";
	return access(wireless.c_str(), F_OK) == 0 || access(phy.c_str(), F_OK) == 0;
}


bool
WpaControlPresent(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	/* Only root may look into the folder. Anybody else asks net_server. */
	return access(ControlPath(name).c_str(), F_OK) == 0 || errno == EACCES;
}


bool
IsWirelessName(const char* name)
{
	if (SysfsWireless(name))
		return true;
	/* A control socket counts only when the test (or an admin) pointed
	   the directory somewhere other than the live supplicant path.
	   That keeps a stray name from being treated as a phy, and it keeps
	   tests off /var/run/wpa_supplicant. */
	const char* override = getenv("KANSO_WPA_CTRL_DIR");
	if (override == NULL || override[0] == '\0')
		return false;
	return WpaControlPresent(name);
}


status_t
WpaCommand(const char* name, const char* command, std::string& reply)
{
	reply.clear();
	if (name == NULL || command == NULL)
		return B_BAD_VALUE;

	std::string remotePath = ControlPath(name);
	if (access(remotePath.c_str(), F_OK) != 0)
		return B_ENTRY_NOT_FOUND;

	int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);

	std::string ctrlDir = ControlDirectory();
	std::string localDir = access(ctrlDir.c_str(), W_OK) == 0 ? ctrlDir : "/tmp";
	std::string localPath = localDir + "/.kanso-wpa-"
		+ std::to_string(getpid()) + "-" + std::to_string(fd);
	sockaddr_un local;
	memset(&local, 0, sizeof(local));
	local.sun_family = AF_UNIX;
	if (localPath.size() >= sizeof(local.sun_path)) {
		close(fd);
		return B_NAME_TOO_LONG;
	}
	memcpy(local.sun_path, localPath.c_str(), localPath.size() + 1);
	unlink(local.sun_path);
	if (bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
		int error = errno;
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}

	sockaddr_un remote;
	memset(&remote, 0, sizeof(remote));
	remote.sun_family = AF_UNIX;
	memcpy(remote.sun_path, remotePath.c_str(), remotePath.size() + 1);

	size_t length = strlen(command);
	ssize_t sent = sendto(fd, command, length, 0,
		reinterpret_cast<sockaddr*>(&remote), sizeof(remote));
	if (sent < 0) {
		int error = errno;
		unlink(local.sun_path);
		close(fd);
		if (error == ENOENT)
			return B_ENTRY_NOT_FOUND;
		return B_FROM_POSIX_ERROR(error);
	}

	pollfd pfd;
	pfd.fd = fd;
	pfd.events = POLLIN;
	int waited = poll(&pfd, 1, 2000);
	if (waited < 0) {
		int error = errno;
		unlink(local.sun_path);
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}
	if (waited == 0) {
		unlink(local.sun_path);
		close(fd);
		return B_TIMED_OUT;
	}

	char buffer[8192];
	ssize_t got = recv(fd, buffer, sizeof(buffer) - 1, 0);
	int error = errno;
	unlink(local.sun_path);
	close(fd);
	if (got < 0)
		return B_FROM_POSIX_ERROR(error);
	buffer[got] = '\0';
	reply.assign(buffer, got);
	while (!reply.empty()
		&& (reply.back() == '\n' || reply.back() == '\r')) {
		reply.pop_back();
	}
	if (reply.compare(0, 4, "FAIL") == 0)
		return B_ERROR;
	return B_OK;
}


status_t
WpaQuery(const char* name, const char* command, std::string& reply)
{
	status_t status = WpaCommand(name, command, reply);
	const char* override = getenv("KANSO_WPA_CTRL_DIR");
	if (status == B_OK || geteuid() == 0
		|| (override != NULL && override[0] != '\0')) {
		return status;
	}

	BMessage message(kMsgQueryWireless);
	message.AddString("device", name);
	message.AddString("command", command);
	BMessage answer;
	status = SendToNetServer(message, &answer);
	if (status != B_OK)
		return status;
	if (answer.FindInt32("status", &status) != B_OK)
		return B_ERROR;
	BString text;
	if (answer.FindString("reply", &text) == B_OK)
		reply.assign(text.String(), text.Length());
	return status;
}


std::string
WpaUnescape(const std::string& text)
{
	std::string out;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] != '\\' || i + 1 == text.size()) {
			out += text[i];
			continue;
		}
		char next = text[++i];
		if (next == 'n')
			out += '\n';
		else if (next == 'r')
			out += '\r';
		else if (next == 't')
			out += '\t';
		else if (next == 'e')
			out += '\033';
		else if (next == 'x' && i + 2 < text.size()
			&& isxdigit((unsigned char)text[i + 1])
			&& isxdigit((unsigned char)text[i + 2])) {
			out += (char)strtol(text.substr(i + 1, 2).c_str(), NULL, 16);
			i += 2;
		} else
			out += next;
	}
	return out;
}


/* One line of LIST_NETWORKS: id, name, station, flags. */
struct ListedNetwork {
	int			id;
	std::string	ssid;
	bool		disabled;
};


static status_t
ListNetworks(const char* name, std::vector<ListedNetwork>& networks)
{
	std::string text;
	status_t status = WpaCommand(name, "LIST_NETWORKS", text);
	if (status != B_OK)
		return status;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(at, end - at);
		at = end + 1;
		size_t first = line.find('\t');
		size_t second = first == std::string::npos ? first
			: line.find('\t', first + 1);
		if (second == std::string::npos || !isdigit((unsigned char)line[0]))
			continue;
		ListedNetwork network;
		network.id = atoi(line.c_str());
		network.ssid = WpaUnescape(line.substr(first + 1, second - first - 1));
		network.disabled = line.find("DISABLED", second) != std::string::npos;
		networks.push_back(network);
	}
	return B_OK;
}


static status_t
SetField(const char* name, int id, const std::string& field)
{
	std::string reply;
	return WpaCommand(name, ("SET_NETWORK " + std::to_string(id) + " "
		+ field).c_str(), reply);
}


static status_t
OnNetwork(const char* name, const char* verb, int id)
{
	std::string reply;
	return WpaCommand(name, (std::string(verb) + " "
		+ std::to_string(id)).c_str(), reply);
}


/* SELECT_NETWORK returns before the handshake finishes. A wrong password
   comes back as a disabled network. A socket that is not a supplicant (the
   unit test) has no wpa_state line, and that is success. */
static status_t
WaitJoined(const char* name, int id, const std::atomic<bool>* cancel)
{
	for (int attempt = 0; attempt < 24; attempt++) {
		if (cancel != NULL && cancel->load())
			return B_CANCELED;
		std::string text;
		status_t status = WpaCommand(name, "STATUS", text);
		if (status != B_OK)
			return status;
		if (text.find("wpa_state=") == std::string::npos)
			return B_OK;
		/* For a moment the state is still that of the last network. */
		if (text.find("wpa_state=COMPLETED") != std::string::npos
			&& text.find("\nid=" + std::to_string(id) + "\n")
				!= std::string::npos) {
			return B_OK;
		}

		std::vector<ListedNetwork> list;
		if (ListNetworks(name, list) == B_OK) {
			for (size_t i = 0; i < list.size(); i++) {
				if (list[i].id == id && list[i].disabled)
					return B_PERMISSION_DENIED;
			}
		}
		usleep(500000);
	}
	return B_TIMED_OUT;
}


/* Where the network was seen, as the end of a SELECT_NETWORK. The supplicant
   then looks there first and not at every channel. Empty when it was not. */
static std::string
ChannelsOf(const char* name, const std::string& ssid)
{
	std::string text;
	if (WpaCommand(name, "SCAN_RESULTS", text) != B_OK)
		return "";
	std::string channels;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = std::min(text.find('\n', at), text.size());
		std::string line = text.substr(at, end - at);
		at = end + 1;
		/* station, channel, signal, flags, name */
		size_t tabs[4];
		size_t from = 0;
		int found = 0;
		while (found < 4 && (from = line.find('\t', from))
				!= std::string::npos)
			tabs[found++] = from++;
		if (found < 4 || WpaUnescape(line.substr(tabs[3] + 1)) != ssid)
			continue;
		int channel = atoi(line.c_str() + tabs[0] + 1);
		std::string one = std::to_string(channel);
		if (channel > 0 && ("," + channels + ",").find("," + one + ",")
				== std::string::npos)
			channels += (channels.empty() ? "" : ",") + one;
	}
	return channels.empty() ? "" : " freq=" + channels;
}


status_t
WpaJoin(const char* name, const std::string& ssid, const std::string& password,
	bool hidden, const std::atomic<bool>* cancel)
{
	if (ssid.empty() || ssid.size() > 32
		|| password.find('\n') != std::string::npos) {
		return B_BAD_VALUE;
	}

	/* The same network twice would leave two passwords to try. */
	std::vector<ListedNetwork> list;
	status_t status = ListNetworks(name, list);
	if (status != B_OK)
		return status;

	std::string reply;
	status = WpaCommand(name, "ADD_NETWORK", reply);
	if (status != B_OK)
		return status;
	int id = atoi(reply.c_str());

	/* The name as hex digits, so no byte of it means anything. */
	std::string hex;
	for (size_t i = 0; i < ssid.size(); i++) {
		char digits[3];
		snprintf(digits, sizeof(digits), "%02x", (unsigned char)ssid[i]);
		hex += digits;
	}
	status = SetField(name, id, "ssid " + hex);
	if (status == B_OK && hidden)
		status = SetField(name, id, "scan_ssid 1");
	if (status == B_OK && !password.empty()) {
		status = SetField(name, id, password.size() == 64 ? "psk " + password
			: "psk \"" + password + "\"");
		if (status == B_OK && SetField(name, id, "key_mgmt WPA-PSK SAE") != B_OK)
			status = SetField(name, id, "key_mgmt WPA-PSK");
	} else if (status == B_OK)
		status = SetField(name, id, "key_mgmt NONE");

	/* A look through every channel would hold this up for seconds. None may
	   be running, so the answer does not matter. */
	if (status == B_OK) {
		WpaCommand(name, "ABORT_SCAN", reply);
		std::string select = "SELECT_NETWORK " + std::to_string(id)
			+ ChannelsOf(name, ssid);
		status = WpaCommand(name, select.c_str(), reply);
	}
	if (status == B_OK)
		status = WaitJoined(name, id, cancel);
	if (status != B_OK) {
		OnNetwork(name, "REMOVE_NETWORK", id);
		return status;
	}

	for (size_t i = 0; i < list.size(); i++) {
		if (list[i].ssid == ssid && list[i].id != id)
			OnNetwork(name, "REMOVE_NETWORK", list[i].id);
	}
	/* SELECT_NETWORK switched the other ones off. */
	WpaCommand(name, "ENABLE_NETWORK all", reply);
	return B_OK;
}


status_t
WpaDisconnect(const char* name)
{
	std::string reply;
	return WpaCommand(name, "DISCONNECT", reply);
}


status_t
WpaForget(const char* name, const std::string& ssid)
{
	std::vector<ListedNetwork> list;
	status_t status = ListNetworks(name, list);
	for (size_t i = 0; status == B_OK && i < list.size(); i++) {
		if (list[i].ssid == ssid)
			status = OnNetwork(name, "REMOVE_NETWORK", list[i].id);
	}
	return status;
}

} // namespace kanso
