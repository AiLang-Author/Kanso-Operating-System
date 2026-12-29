#include "../JailCopy.h"

#include <gtest/gtest.h>

#include <dirent.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <sstream>

using namespace kanso::filepicker;

namespace {

class JailCopy : public ::testing::Test {
protected:
	void SetUp() override
	{
		char base[] = "/tmp/jailcopy-XXXXXX";
		ASSERT_NE(mkdtemp(base), nullptr);
		root = base;
		ASSERT_EQ(mkdir((root + "/tmp").c_str(), 0700), 0);
		ASSERT_EQ(mkdir((root + "/docs").c_str(), 0700), 0);
		tmpFd = open((root + "/tmp").c_str(), O_RDONLY | O_DIRECTORY);
		ASSERT_GE(tmpFd, 0);
		jail.id = "iceweasel";
		jail.instance = "77";
		jail.uid = getuid();
	}

	void TearDown() override
	{
		close(tmpFd);
		ASSERT_EQ(system(("rm -rf '" + root + "'").c_str()), 0);
	}

	std::string Write(const std::string& name, const std::string& data)
	{
		std::string path = root + "/docs/" + name;
		std::ofstream(path, std::ios::binary) << data;
		return path;
	}

	// The jail's /tmp is root/tmp here.
	std::string OnHost(const std::string& jailPath) { return root + jailPath; }

	std::string Read(const std::string& path)
	{
		std::ifstream in(path, std::ios::binary);
		std::stringstream text;
		text << in.rdbuf();
		return text.str();
	}

	int Entries()
	{
		int count = 0;
		DIR* dir = opendir((root + "/tmp").c_str());
		while (struct dirent* e = readdir(dir))
			count += e->d_name[0] != '.';
		closedir(dir);
		return count;
	}

	std::string root;
	int tmpFd = -1;
	Jail jail;
	std::string path;
	std::string why;
};

}  // namespace

TEST(JailCgroup, AcceptsOnlyAJailOfThisSession)
{
	Jail jail;
	ASSERT_TRUE(parse_jail_cgroup("0::/kanso/session-1000/jail-iceweasel-5665\n",
		1000, &jail));
	EXPECT_EQ(jail.id, "iceweasel");
	EXPECT_EQ(jail.instance, "5665");
	ASSERT_TRUE(parse_jail_cgroup("0::/kanso/session-1000/jail-mail-hound-9\n",
		1000, &jail));
	EXPECT_EQ(jail.id, "mail-hound");
	const char* refused[] = {
		"", "0::/", "0::/kanso/session-1000/apps\n",
		"0::/kanso/session-1001/jail-iceweasel-5665\n",
		"0::/kanso/session-1000/jail-iceweasel-5665/child\n",
		"0::/kanso/session-1000/jail-../../x-1\n",
		"0::/kanso/session-1000/jail-..-1\n",
		"0::/kanso/session-1000/jail-iceweasel-\n",
		"0::/kanso/session-1000/jail-iceweasel-5x\n",
		"0::/kanso/session-1000/jail-a-1\n0::/kanso/session-1000/jail-b-2\n",
	};
	for (const char* text : refused)
		EXPECT_FALSE(parse_jail_cgroup(text, 1000, &jail)) << text;
}

TEST_F(JailCopy, CopiesContentNameAndDate)
{
	std::string data(3 * 1024 * 1024 + 17, 'k');
	std::string name = "h\xc3\xa9llo my file \"1\".txt";
	std::string source = Write(name, data);
	struct timespec times[2] = {{1000, 0}, {1234567, 0}};
	ASSERT_EQ(utimensat(AT_FDCWD, source.c_str(), times, 0), 0);
	ASSERT_TRUE(copy_into_jail(tmpFd, jail, source, name, nullptr, &path, &why))
		<< why;
	EXPECT_EQ(path.compare(0, 15, "/tmp/picked-77-"), 0) << path;
	EXPECT_EQ(path.substr(path.rfind('/') + 1), name);
	EXPECT_EQ(Read(OnHost(path)), data);
	struct stat st;
	ASSERT_EQ(stat(OnHost(path).c_str(), &st), 0);
	EXPECT_EQ(st.st_mtim.tv_sec, 1234567);
	EXPECT_EQ(st.st_mode & 0777, 0600u);
}

TEST_F(JailCopy, ChangingTheCopyLeavesTheOriginal)
{
	std::string source = Write("a.txt", "original");
	ASSERT_TRUE(copy_into_jail(tmpFd, jail, source, "a.txt", nullptr, &path,
		&why));
	std::ofstream(OnHost(path)) << "changed by the browser";
	EXPECT_EQ(Read(source), "original");
}

TEST_F(JailCopy, SameNameTwiceGivesTwoFiles)
{
	std::string source = Write("a.txt", "one");
	std::string second;
	ASSERT_TRUE(copy_into_jail(tmpFd, jail, source, "a.txt", nullptr, &path,
		&why));
	ASSERT_TRUE(copy_into_jail(tmpFd, jail, source, "a.txt", nullptr, &second,
		&why));
	EXPECT_NE(path, second);
}

TEST_F(JailCopy, RefusesFoldersPipesMissingFilesAndBadNames)
{
	ASSERT_EQ(mkfifo((root + "/docs/pipe").c_str(), 0600), 0);
	EXPECT_FALSE(copy_into_jail(tmpFd, jail, root + "/docs/pipe", "pipe",
		nullptr, &path, &why));
	EXPECT_FALSE(copy_into_jail(tmpFd, jail, root + "/docs", "docs", nullptr,
		&path, &why));
	EXPECT_FALSE(copy_into_jail(tmpFd, jail, root + "/none", "none", nullptr,
		&path, &why));
	std::string source = Write("a.txt", "x");
	for (const char* name : {"", ".", "..", "../a", "a/b"}) {
		EXPECT_FALSE(copy_into_jail(tmpFd, jail, source, name, nullptr, &path,
			&why)) << name;
		EXPECT_EQ(why, "name");
	}
	EXPECT_EQ(Entries(), 0);
}

TEST_F(JailCopy, CancelLeavesNothing)
{
	std::string source = Write("big", std::string(5 * 1024 * 1024, 'x'));
	int asked = 0;
	EXPECT_FALSE(copy_into_jail(tmpFd, jail, source, "big",
		[&asked] { return ++asked > 2; }, &path, &why));
	EXPECT_EQ(why, "cancelled");
	EXPECT_EQ(Entries(), 0);
}

// The jailed program swaps the new folder for a link to the user's files
// while the copy runs. The copy must not appear there.
TEST_F(JailCopy, SwappedFolderDoesNotRedirectTheCopy)
{
	std::string source = Write("a.txt", std::string(3 * 1024 * 1024, 'x'));
	std::string victim = root + "/victim";
	ASSERT_EQ(mkdir(victim.c_str(), 0700), 0);
	bool swapped = false;
	copy_into_jail(tmpFd, jail, source, "a.txt", [&] {
		if (!swapped) {
			DIR* dir = opendir((root + "/tmp").c_str());
			while (struct dirent* e = readdir(dir)) {
				if (strncmp(e->d_name, "picked-", 7) == 0) {
					std::string p = root + "/tmp/" + e->d_name;
					EXPECT_EQ(rename(p.c_str(), (root + "/tmp/moved").c_str()),
						0);
					EXPECT_EQ(symlink(victim.c_str(), p.c_str()), 0);
					swapped = true;
					break;
				}
			}
			closedir(dir);
		}
		return false;
	}, &path, &why);
	EXPECT_TRUE(swapped);
	EXPECT_NE(access((victim + "/a.txt").c_str(), F_OK), 0);
}

TEST_F(JailCopy, PurgeKeepsLiveRunsAndFollowsNoLink)
{
	std::string source = Write("a.txt", "x");
	std::string live;
	ASSERT_TRUE(copy_into_jail(tmpFd, jail, source, "a.txt", nullptr, &live,
		&why));
	jail.instance = "12";
	ASSERT_TRUE(copy_into_jail(tmpFd, jail, source, "a.txt", nullptr, &path,
		&why));
	// A link named like one of our folders, to the user's documents.
	ASSERT_EQ(symlink((root + "/docs").c_str(),
		(root + "/tmp/picked-13-0").c_str()), 0);
	// And a link to a document inside an ended run's folder.
	std::string folder = OnHost(path).substr(0, OnHost(path).rfind('/'));
	ASSERT_EQ(symlink(source.c_str(), (folder + "/link").c_str()), 0);
	ASSERT_EQ(mkdir((root + "/tmp/other").c_str(), 0700), 0);
	purge_ended_runs(tmpFd, [](const std::string& n) { return n == "77"; });
	EXPECT_EQ(access(OnHost(live).c_str(), F_OK), 0);
	EXPECT_NE(access(OnHost(path).c_str(), F_OK), 0);
	EXPECT_EQ(Read(source), "x");
	EXPECT_EQ(access((root + "/tmp/other").c_str(), F_OK), 0);
}

TEST_F(JailCopy, LinkPlantedInTheSharedFolderIsRefused)
{
	std::string secret = Write("secret.txt", "secret");
	std::string shared = root + "/shared";
	ASSERT_EQ(mkdir(shared.c_str(), 0700), 0);
	ASSERT_EQ(symlink(secret.c_str(), (shared + "/invoice.pdf").c_str()), 0);
	std::string source;
	EXPECT_FALSE(resolve_pick(shared + "/invoice.pdf", shared, &source));
	// A folder swapped for a link after the pick.
	ASSERT_EQ(symlink((root + "/docs").c_str(), (shared + "/sub").c_str()), 0);
	EXPECT_FALSE(copy_into_jail(tmpFd, jail, shared + "/sub/secret.txt",
		"secret.txt", nullptr, &path, &why));
	EXPECT_EQ(why, "read");
	EXPECT_FALSE(copy_into_jail(tmpFd, jail, shared + "/invoice.pdf",
		"invoice.pdf", nullptr, &path, &why));
	EXPECT_EQ(Entries(), 0);
}

TEST_F(JailCopy, LinkThePersonMadeIsFollowed)
{
	std::string file = Write("real.txt", "data");
	std::string link = root + "/docs/link.txt";
	ASSERT_EQ(symlink(file.c_str(), link.c_str()), 0);
	std::string source;
	ASSERT_TRUE(resolve_pick(link, root + "/shared", &source));
	ASSERT_TRUE(copy_into_jail(tmpFd, jail, source, "link.txt", nullptr, &path,
		&why));
	EXPECT_EQ(Read(OnHost(path)), "data");
	discard_copy(tmpFd, path);
	EXPECT_EQ(Entries(), 0);
	EXPECT_EQ(Read(file), "data");
}
