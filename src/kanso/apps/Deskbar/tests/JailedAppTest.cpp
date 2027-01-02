#include "JailedApp.h"

#include <gtest/gtest.h>
#include <unistd.h>

static const char*
Name(const char* cgroup)
{
	const JailedApp* app = JailedAppForCgroup(cgroup);
	return app != nullptr ? app->name : "";
}


TEST(JailedApp, KnowsTheJailsOfTheMenuPrograms)
{
	EXPECT_STREQ("VS Code", Name("0::/kanso/session-1000/jail-vscode-18436\n"));
	EXPECT_STREQ("Iceweasel",
		Name("0::/kanso/session-1001/jail-iceweasel-15747\n"));
	EXPECT_STREQ("Mail Hound", Name("0::/kanso/session-1000/jail-mailhound-7"));
	EXPECT_STREQ("VS Code", Name("0::/kanso/session-1000/jail-vscode-7/sub\n"));
}


TEST(JailedApp, LeavesEverythingElseAlone)
{
	EXPECT_EQ(nullptr, JailedAppForCgroup(nullptr));
	EXPECT_STREQ("", Name(""));
	EXPECT_STREQ("", Name("0::/kanso/session-1000\n"));
	EXPECT_STREQ("", Name("0::/kanso/session-1000/jail-depot-5\n"));
	EXPECT_STREQ("", Name("0::/kanso/session-1000/jail-vscodex-5\n"));
	EXPECT_STREQ("", Name("0::/kanso/session-1000/jail-vscode-\n"));
	EXPECT_STREQ("", Name("0::/kanso/session-1000/jail-vscode-5x\n"));
	EXPECT_STREQ("", Name("0::/kanso/session-/jail-vscode-5\n"));
	EXPECT_STREQ("", Name("0::/other/session-1000/jail-vscode-5\n"));
}


TEST(JailedApp, FindsTheProgramOfASignature)
{
	const JailedApp* app
		= JailedAppForSignature("application/x-vnd.kanso-VSCodeLauncher");
	ASSERT_NE(nullptr, app);
	EXPECT_STREQ("/usr/bin/VSCode", app->program);
	EXPECT_EQ(nullptr, JailedAppForSignature("application/x-vnd.Be-TSKB"));
	EXPECT_EQ(nullptr, JailedAppForSignature(nullptr));
}


TEST(JailedApp, ThisTestRunsInNoJail)
{
	EXPECT_EQ(nullptr, JailedAppForTeam(getpid()));
	EXPECT_EQ(nullptr, JailedAppForTeam(-1));
}
