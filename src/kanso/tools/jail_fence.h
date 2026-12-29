// The internet fence of a jail (JAIL-001 J2).
//
// A jail shares the host's network namespace, so nftables rules outside it
// decide where its sockets may go: the internet, the DNS servers in
// resolv.conf, and the web search on 127.0.0.1:8888. This PC's own ports
// and the home network are refused. The kernel matches the cgroup a socket
// was created in, which a jailed program cannot leave.
//
// Abstract unix sockets do not pass nftables. The full jail gate is for
// those.
#ifndef KANSO_JAIL_FENCE_H
#define KANSO_JAIL_FENCE_H

#include <string>
#include <vector>

namespace kanso {
namespace jail {

struct FenceJail {
	std::string cgroup;  // "kanso/session-1000/jail-iceweasel-123"
	bool home = false;   // may reach the home network
};

// Address blocks this PC is attached to ("192.168.1.0/24", "2001:db8::/64").
struct FenceNet {
	std::vector<std::string> v4;
	std::vector<std::string> v6;
};

// The DNS servers of a resolv.conf text.
FenceNet FenceResolvers(const std::string& resolvConf);

// The nft script that replaces the whole table in one transaction, so a
// running jail is never without its rules.
std::string FenceScript(const std::vector<FenceJail>& jails,
	const FenceNet& resolvers, const FenceNet& attached);

// Loads the rules for every jail cgroup that exists now. Call it after the
// jail's cgroup is made and before its program starts. False: do not start
// the program.
bool FenceLoad(std::string* why);

}  // namespace jail
}  // namespace kanso

#endif
