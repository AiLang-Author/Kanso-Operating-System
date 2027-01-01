#include "jail_fence.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <iterator>
#include <set>
#include <sstream>

namespace kanso {
namespace jail {

namespace {

const char kCgroups[] = "/sys/fs/cgroup/";
const char kSessions[] = "/sys/fs/cgroup/kanso";
const char kLock[] = "/run/kanso/jail-fence.lock";
// kanso-accounts keeps a root-owned file per account while kanso-lan is on.
const char kHomeSwitch[] = "/data/kanso/lan/";
const char kNft[] = "/usr/sbin/nft";

bool
IsAddress(int family, const std::string& text)
{
	unsigned char raw[sizeof(struct in6_addr)];
	return inet_pton(family, text.c_str(), raw) == 1;
}

// Address and netmask to "network/bits". Empty for an odd mask.
std::string
Block(int family, const unsigned char* address, const unsigned char* mask,
	size_t size)
{
	unsigned char net[16];
	int bits = 0;
	bool ended = false;
	for (size_t i = 0; i < size * 8; i++) {
		bool set = (mask[i / 8] & (0x80 >> (i % 8))) != 0;
		if (set && ended)
			return "";
		if (set)
			bits++;
		else
			ended = true;
	}
	for (size_t i = 0; i < size; i++)
		net[i] = address[i] & mask[i];
	char text[INET6_ADDRSTRLEN];
	if (bits == 0 || inet_ntop(family, net, text, sizeof(text)) == nullptr)
		return "";
	return std::string(text) + "/" + std::to_string(bits);
}

bool
AttachedNets(FenceNet* nets)
{
	struct ifaddrs* list = nullptr;
	if (getifaddrs(&list) != 0)
		return false;
	for (struct ifaddrs* it = list; it != nullptr; it = it->ifa_next) {
		if (it->ifa_addr == nullptr || it->ifa_netmask == nullptr
			|| (it->ifa_flags & IFF_LOOPBACK) != 0)
			continue;
		std::string block;
		if (it->ifa_addr->sa_family == AF_INET) {
			block = Block(AF_INET, reinterpret_cast<unsigned char*>(
				&reinterpret_cast<sockaddr_in*>(it->ifa_addr)->sin_addr),
				reinterpret_cast<unsigned char*>(
				&reinterpret_cast<sockaddr_in*>(it->ifa_netmask)->sin_addr), 4);
			if (!block.empty())
				nets->v4.push_back(block);
		} else if (it->ifa_addr->sa_family == AF_INET6) {
			block = Block(AF_INET6, reinterpret_cast<unsigned char*>(
				&reinterpret_cast<sockaddr_in6*>(it->ifa_addr)->sin6_addr),
				reinterpret_cast<unsigned char*>(
				&reinterpret_cast<sockaddr_in6*>(it->ifa_netmask)->sin6_addr),
				16);
			if (!block.empty())
				nets->v6.push_back(block);
		}
	}
	freeifaddrs(list);
	return true;
}

bool
HomeAllowed(const std::string& uid)
{
	struct passwd* pw = getpwuid(static_cast<uid_t>(strtoul(uid.c_str(),
		nullptr, 10)));
	if (pw == nullptr)
		return false;
	struct stat st;
	return lstat((kHomeSwitch + std::string(pw->pw_name)).c_str(), &st) == 0
		&& S_ISREG(st.st_mode) && st.st_uid == 0;
}

std::vector<std::string>
Folders(const std::string& path, const std::string& prefix)
{
	std::vector<std::string> names;
	DIR* dir = opendir(path.c_str());
	if (dir == nullptr)
		return names;
	while (struct dirent* entry = readdir(dir)) {
		if (entry->d_type == DT_DIR
			&& strncmp(entry->d_name, prefix.c_str(), prefix.size()) == 0)
			names.push_back(entry->d_name);
	}
	closedir(dir);
	return names;
}

std::vector<FenceJail>
RunningJails()
{
	std::vector<FenceJail> jails;
	for (const std::string& session : Folders(kSessions, "session-")) {
		bool home = HomeAllowed(session.substr(strlen("session-")));
		std::string path = std::string(kSessions) + "/" + session;
		for (const std::string& jail : Folders(path, "jail-")) {
			jails.push_back({path.substr(strlen(kCgroups)) + "/" + jail,
				home, JailLocalPort(session, jail)});
		}
	}
	return jails;
}

bool
RunNft(const std::string& script, std::string* why)
{
	int in[2];
	if (pipe2(in, O_CLOEXEC) != 0) {
		*why = "fence pipe";
		return false;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(in[0]);
		close(in[1]);
		*why = "fence fork";
		return false;
	}
	if (pid == 0) {
		signal(SIGPIPE, SIG_DFL);
		dup2(in[0], 0);
		char* const argv[] = {const_cast<char*>("nft"),
			const_cast<char*>("-f"), const_cast<char*>("-"), nullptr};
		char* const envp[] = {nullptr};
		execve(kNft, argv, envp);
		_exit(127);
	}
	close(in[0]);
	size_t done = 0;
	while (done < script.size()) {
		ssize_t n = write(in[1], script.data() + done, script.size() - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		done += static_cast<size_t>(n);
	}
	close(in[1]);
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	if (done != script.size() || !WIFEXITED(status)
		|| WEXITSTATUS(status) != 0) {
		*why = "the internet fence did not load";
		return false;
	}
	return true;
}

void
AddSet(std::ostringstream& out, const std::string& name,
	const std::string& type, const std::set<std::string>& elements)
{
	out << "\tset " << name << " {\n\t\ttype " << type << "\n";
	if (type != "cgroupsv2")
		out << "\t\tflags interval\n\t\tauto-merge\n";
	if (!elements.empty()) {
		out << "\t\telements = { ";
		const char* comma = "";
		for (const std::string& element : elements) {
			out << comma << element;
			comma = ", ";
		}
		out << " }\n";
	}
	out << "\t}\n";
}

// The number after prefix, when text is exactly prefix and digits.
bool
NumberAfter(const std::string& text, const std::string& prefix,
	unsigned long* number)
{
	if (text.compare(0, prefix.size(), prefix) != 0)
		return false;
	std::string digits = text.substr(prefix.size());
	if (digits.empty() || digits.size() > 9
		|| digits.find_first_not_of("0123456789") != std::string::npos)
		return false;
	*number = strtoul(digits.c_str(), nullptr, 10);
	return true;
}

}  // namespace

int
VSCodePort(unsigned long uid)
{
	return uid >= 1000 && uid < 1100 ? 8390 + static_cast<int>(uid - 1000) : 0;
}

int
JailLocalPort(const std::string& session, const std::string& jail)
{
	unsigned long uid = 0;
	unsigned long pid = 0;
	if (!NumberAfter(session, "session-", &uid)
		|| !NumberAfter(jail, "jail-vscode-", &pid))
		return 0;
	return VSCodePort(uid);
}

FenceNet
FenceResolvers(const std::string& resolvConf)
{
	FenceNet servers;
	std::istringstream lines(resolvConf);
	std::string line;
	while (std::getline(lines, line)) {
		std::istringstream words(line);
		std::string key;
		std::string address;
		if (!(words >> key >> address) || key != "nameserver")
			continue;
		if (IsAddress(AF_INET, address))
			servers.v4.push_back(address);
		else if (IsAddress(AF_INET6, address.substr(0, address.find('%'))))
			servers.v6.push_back(address.substr(0, address.find('%')));
	}
	return servers;
}

std::string
FenceScript(const std::vector<FenceJail>& jails, const FenceNet& resolvers,
	const FenceNet& attached)
{
	std::set<std::string> all;
	std::set<std::string> home;
	for (const FenceJail& jail : jails) {
		all.insert("\"" + jail.cgroup + "\"");
		if (jail.home)
			home.insert("\"" + jail.cgroup + "\"");
	}
	std::set<std::string> home4 = {"10.0.0.0/8", "100.64.0.0/10",
		"169.254.0.0/16", "172.16.0.0/12", "192.168.0.0/16"};
	std::set<std::string> home6 = {"fc00::/7", "fe80::/10", "fec0::/10"};
	home4.insert(attached.v4.begin(), attached.v4.end());
	home6.insert(attached.v6.begin(), attached.v6.end());

	std::ostringstream out;
	// The first line makes the delete work when there is no table yet.
	out << "table inet kanso_jail\ndelete table inet kanso_jail\n"
		<< "table inet kanso_jail {\n";
	AddSet(out, "jails", "cgroupsv2", all);
	AddSet(out, "home_jails", "cgroupsv2", home);
	AddSet(out, "dns4", "ipv4_addr",
		{resolvers.v4.begin(), resolvers.v4.end()});
	AddSet(out, "dns6", "ipv6_addr",
		{resolvers.v6.begin(), resolvers.v6.end()});
	AddSet(out, "home4", "ipv4_addr", home4);
	AddSet(out, "home6", "ipv6_addr", home6);
	// Everything addressed to this PC leaves through lo, also its own
	// addresses on the network.
	out << R"(	chain refuse {
		meta l4proto tcp reject with tcp reset
		reject with icmpx admin-prohibited
	}
	chain jailed {
		meta l4proto { tcp, udp } th dport 53 ip daddr @dns4 accept
		meta l4proto { tcp, udp } th dport 53 ip6 daddr @dns6 accept
		ip daddr 127.0.0.1 tcp dport 8888 accept
)";
	for (const FenceJail& jail : jails) {
		if (jail.localPort > 0) {
			out << "\t\tsocket cgroupv2 level 3 \"" << jail.cgroup
				<< "\" ip daddr 127.0.0.1 tcp dport " << jail.localPort
				<< " accept\n";
		}
	}
	out << R"(		oifname "lo" goto refuse
		socket cgroupv2 level 3 @home_jails ip daddr @home4 accept
		socket cgroupv2 level 3 @home_jails ip6 daddr @home6 accept
		ip daddr @home4 goto refuse
		ip6 daddr @home6 goto refuse
		ip daddr { 0.0.0.0/8, 127.0.0.0/8, 224.0.0.0-255.255.255.255 } goto refuse
		ip6 daddr { ::/127, ::ffff:0:0/96, ff00::/8 } goto refuse
	}
	chain output {
		type filter hook output priority filter; policy accept;
		socket cgroupv2 level 3 @jails goto jailed
	}
}
)";
	return out.str();
}

bool
FenceLoad(std::string* why)
{
	// One loader at a time. A jail's cgroup exists before its loader takes
	// the lock, so a later loader lists it too.
	int lock = open(kLock, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (lock < 0 || flock(lock, LOCK_EX) != 0) {
		if (lock >= 0)
			close(lock);
		*why = "fence lock";
		return false;
	}
	FenceNet attached;
	bool ok = AttachedNets(&attached);
	if (!ok)
		*why = "fence cannot list the networks";
	if (ok) {
		std::ifstream file("/etc/resolv.conf");
		std::string resolv((std::istreambuf_iterator<char>(file)),
			std::istreambuf_iterator<char>());
		// nft refuses the whole script when a listed jail has just ended.
		// List them again.
		ok = false;
		for (int i = 0; i < 10 && !ok; i++) {
			if (i > 0)
				usleep(20000);
			ok = RunNft(FenceScript(RunningJails(), FenceResolvers(resolv),
				attached), why);
		}
	}
	close(lock);
	return ok;
}

}  // namespace jail
}  // namespace kanso
