#include "jail_fence.h"

#include <gtest/gtest.h>

using namespace kanso::jail;

TEST(JailFence, ReadsOnlyRealResolverAddresses)
{
	FenceNet found = FenceResolvers("# nameserver 9.9.9.9\n"
		"search home\nnameserver 192.168.1.1\nnameserver fe80::1%eth0\n"
		"nameserver 2001:db8::53\nnameserver 1.1.1.1; accept\n"
		"nameserver } evil\nnameserver\n");
	EXPECT_EQ(found.v4, std::vector<std::string>({"192.168.1.1"}));
	EXPECT_EQ(found.v6, std::vector<std::string>({"fe80::1", "2001:db8::53"}));
}

TEST(JailFence, HomeNetworkOnlyForJailsThatMayReachIt)
{
	std::string script = FenceScript({{"kanso/session-1/jail-a-1", false},
		{"kanso/session-2/jail-b-2", true}}, {}, {});
	size_t jails = script.find("set jails");
	size_t home = script.find("set home_jails");
	size_t dns = script.find("set dns4");
	ASSERT_NE(jails, std::string::npos);
	ASSERT_LT(home, dns);
	std::string all = script.substr(jails, home - jails);
	std::string allowed = script.substr(home, dns - home);
	EXPECT_NE(all.find("jail-a-1"), std::string::npos);
	EXPECT_NE(all.find("jail-b-2"), std::string::npos);
	EXPECT_EQ(allowed.find("jail-a-1"), std::string::npos);
	EXPECT_NE(allowed.find("jail-b-2"), std::string::npos);
}

TEST(JailFence, AttachedNetworksCountAsHome)
{
	std::string script = FenceScript({}, {}, {{"203.0.113.0/24"},
		{"2001:db8:1::/64"}});
	EXPECT_NE(script.find("203.0.113.0/24"), std::string::npos);
	EXPECT_NE(script.find("2001:db8:1::/64"), std::string::npos);
}

TEST(JailFence, ReplacesTheTableAndRefusesThisPcBeforeAnythingElse)
{
	std::string script = FenceScript({}, {}, {});
	EXPECT_EQ(script.find("table inet kanso_jail\ndelete table"), 0u);
	EXPECT_EQ(script.find("elements = {  }"), std::string::npos);
	size_t lo = script.find("oifname \"lo\" goto refuse");
	ASSERT_NE(lo, std::string::npos);
	EXPECT_LT(lo, script.find("@home_jails ip daddr"));
}

TEST(JailFence, OnlyVSCodesJailHasALocalPort)
{
	EXPECT_EQ(JailLocalPort("session-1000", "jail-vscode-123"), 8390);
	EXPECT_EQ(JailLocalPort("session-1001", "jail-vscode-123"), 8391);
	EXPECT_EQ(JailLocalPort("session-1000", "jail-iceweasel-123"), 0);
	EXPECT_EQ(JailLocalPort("session-1000", "jail-vscode_x-123"), 0);
	EXPECT_EQ(JailLocalPort("session-1000", "jail-vscode-"), 0);
	EXPECT_EQ(JailLocalPort("session-1000", "jail-vscode-1-2"), 0);
	EXPECT_EQ(JailLocalPort("session-0", "jail-vscode-123"), 0);
	EXPECT_EQ(JailLocalPort("session-", "jail-vscode-123"), 0);
}

TEST(JailFence, LocalPortIsOpenForThatJailAloneAndBeforeTheRefusal)
{
	std::string script = FenceScript(
		{{"kanso/session-1000/jail-iceweasel-1", true},
			{"kanso/session-1000/jail-vscode-2", false, 8390}}, {}, {});
	size_t rule = script.find("socket cgroupv2 level 3 "
		"\"kanso/session-1000/jail-vscode-2\" ip daddr 127.0.0.1 "
		"tcp dport 8390 accept\n");
	ASSERT_NE(rule, std::string::npos);
	EXPECT_LT(rule, script.find("oifname \"lo\" goto refuse"));
	EXPECT_EQ(script.find("dport 8390"), script.rfind("dport 8390"));
	EXPECT_EQ(script.find("level 3 \"kanso/session-1000/jail-iceweasel-1\""),
		std::string::npos);
	std::string without = FenceScript(
		{{"kanso/session-1000/jail-iceweasel-1", true}}, {}, {});
	EXPECT_EQ(without.find("8390"), std::string::npos);
}
