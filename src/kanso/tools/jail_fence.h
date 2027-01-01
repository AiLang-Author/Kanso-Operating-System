// The internet fence of a jail (JAIL-001 J2).
//
// A jail shares the host's network namespace, so nftables rules outside it
// decide where its sockets may go: the internet, the DNS servers in
// resolv.conf, and the web search on 127.0.0.1:8888. This PC's own ports
// and the home network are refused. VS Code's window alone may also reach
// its account's own VS Code server (VSCodePort). The kernel matches the cgroup a socket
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
	int localPort = 0;   // the one port on 127.0.0.1 it may reach, 0: none
};

// The port of the account's VS Code server: 8390 for the first account
// (uid 1000), one up for each next one. 0 for an account that has none.
int VSCodePort(unsigned long uid);

// The port a jail may reach on this PC. session is "session-<uid>", jail is
// "jail-<catalog id>-<pid>", as kanso-jaild names its cgroups. A catalog id
// has no '-', so no other app's jail can look like VS Code's.
int JailLocalPort(const std::string& session, const std::string& jail);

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
