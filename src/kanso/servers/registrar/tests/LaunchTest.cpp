#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <Deskbar.h>
#include <Entry.h>
#include <Message.h>
#include <MimeType.h>
#include <NodeInfo.h>
#include <OS.h>
#include <Path.h>
#include <RegistrarDefs.h>
#include <Roster.h>
#include <RosterPrivate.h>
#include <StorageDefs.h>

#include <gtest/gtest.h>


extern char** environ;


namespace {

std::vector<pid_t> gTeams;


std::string
read_file(const std::string& path)
{
	std::ifstream in(path.c_str());
	std::string data;
	std::string line;
	while (std::getline(in, line)) {
		data += line;
		data += '\n';
	}
	return data;
}


bool
wait_for(const std::string& path, const char* needle)
{
	bigtime_t deadline = system_time() + 5000000;
	while (system_time() < deadline) {
		if (read_file(path).find(needle) != std::string::npos)
			return true;
		snooze(20000);
	}
	return false;
}


bool
team_gone(team_id team)
{
	bigtime_t deadline = system_time() + 5000000;
	while (system_time() < deadline) {
		app_info info;
		if (be_roster->GetRunningAppInfo(team, &info) != B_OK)
			return true;
		snooze(20000);
	}
	return false;
}


entry_ref
ref_for(const std::string& path)
{
	entry_ref ref;
	BEntry entry(path.c_str());
	EXPECT_EQ(entry.GetRef(&ref), B_OK);
	return ref;
}


void
mark_application(const std::string& path)
{
	BNode node(path.c_str());
	BNodeInfo info(&node);
	EXPECT_EQ(info.SetType(B_APP_MIME_TYPE), B_OK);
}


std::string
copy_app(const std::string& dir, const char* source, const char* name)
{
	std::string dest = dir + "/" + name;
	std::ifstream in(source, std::ios::binary);
	std::ofstream out(dest.c_str(), std::ios::binary);
	out << in.rdbuf();
	out.close();
	chmod(dest.c_str(), 0755);
	mark_application(dest);
	return dest;
}


status_t
launch_ref(const entry_ref& ref, int argc, const char* const* args,
	team_id* team)
{
	status_t error = be_roster->Launch(&ref, argc, args, team);
	if (error == B_OK && team != NULL && *team > 0)
		gTeams.push_back(*team);
	return error;
}


class RosterLaunch : public ::testing::Test {
protected:
	void SetUp() override
	{
		ASSERT_LT(find_port(B_REGISTRAR_PORT_NAME), 0)
			<< "a registrar is already running";

		char pattern[] = "/tmp/roster-launch-XXXXXX";
		char* made = mkdtemp(pattern);
		ASSERT_NE(made, nullptr);
		fDir = made;

		// The child inherits this. Recent lists must not touch the user's
		// ~/.config/kanso/system/registrar/RosterSettings.
		std::string config = fDir + "/config";
		ASSERT_EQ(mkdir(config.c_str(), 0755), 0);
		ASSERT_EQ(setenv("XDG_CONFIG_HOME", config.c_str(), 1), 0);

		fRegistrar = fork();
		ASSERT_GE(fRegistrar, 0);
		if (fRegistrar == 0) {
			int devnull = open("/dev/null", O_RDONLY);
			if (devnull >= 0)
				dup2(devnull, STDIN_FILENO);
			execl(ROSTER_REGISTRAR, "registrar", (char*)NULL);
			_exit(127);
		}

		bigtime_t deadline = system_time() + 5000000;
		port_id port = -1;
		while (system_time() < deadline) {
			port = find_port(B_REGISTRAR_PORT_NAME);
			if (port >= 0)
				break;
			snooze(20000);
		}
		ASSERT_GE(port, 0);

		BRoster::Private::DeleteBeRoster();
		BRoster::Private::InitBeRoster();
		ASSERT_TRUE(BRoster::Private().IsMessengerValid(false));

		setenv("ROSTER_LAUNCH_LOG", (fDir + "/log").c_str(), 1);
		unlink((fDir + "/log").c_str());
	}

	void TearDown() override
	{
		for (pid_t team : gTeams) {
			kill(team, SIGKILL);
			waitpid(team, NULL, 0);
		}
		gTeams.clear();
		if (fRegistrar > 0) {
			kill(fRegistrar, SIGKILL);
			waitpid(fRegistrar, NULL, 0);
			fRegistrar = -1;
		}
		BRoster::Private::DeleteBeRoster();
		BRoster::Private::InitBeRoster();
	}

	std::string Log() const
	{
		return read_file(fDir + "/log");
	}

	std::string fDir;
	pid_t fRegistrar = -1;
};


int32
ref_count(BMessage& message)
{
	type_code type;
	int32 count = 0;
	if (message.GetInfo("refs", &type, &count) != B_OK)
		return 0;
	return count;
}


std::string
ref_name_at(BMessage& message, int32 index)
{
	entry_ref ref;
	if (message.FindRef("refs", index, &ref) != B_OK || ref.name == NULL)
		return std::string();
	return ref.name;
}


int
count_lines_with(const std::string& text, const char* needle)
{
	int count = 0;
	size_t pos = 0;
	while ((pos = text.find(needle, pos)) != std::string::npos) {
		count++;
		pos += strlen(needle);
	}
	return count;
}


}  // namespace


TEST_F(RosterLaunch, LaunchReturnsTeamAndArgv)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_MULTI, "Multi");
	entry_ref ref = ref_for(app);
	const char* args[] = {"alpha", "beta"};
	team_id team = -1;
	ASSERT_EQ(launch_ref(ref, 2, args, &team), B_OK);
	EXPECT_GT(team, 0);
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));
	std::string log = Log();
	EXPECT_NE(log.find("argv "), std::string::npos);
	EXPECT_NE(log.find("alpha"), std::string::npos);
	EXPECT_NE(log.find("beta"), std::string::npos);
	EXPECT_NE(log.find("ready " + std::to_string(team)), std::string::npos);
}


TEST_F(RosterLaunch, LaunchWithRefSendsRefsReceived)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_MULTI, "Multi");
	std::string docPath = fDir + "/Note";
	FILE* doc = fopen(docPath.c_str(), "w");
	ASSERT_NE(doc, nullptr);
	fputs("note", doc);
	fclose(doc);

	entry_ref appRef = ref_for(app);
	entry_ref docRef = ref_for(docPath);
	BMessage refs(B_REFS_RECEIVED);
	ASSERT_EQ(refs.AddRef("refs", &docRef), B_OK);
	team_id team = -1;
	ASSERT_EQ(be_roster->Launch(&appRef, &refs, &team), B_OK);
	ASSERT_GT(team, 0);
	gTeams.push_back(team);
	ASSERT_TRUE(wait_for(fDir + "/log", "ref Note"));
	EXPECT_NE(Log().find("ready "), std::string::npos);
}


TEST_F(RosterLaunch, ExitBeforeRegisterClearsEntry)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_MULTI, "Multi");
	entry_ref ref = ref_for(app);
	const char* args[] = {"--die"};
	team_id team = -1;
	status_t error = launch_ref(ref, 1, args, &team);
	EXPECT_TRUE(error == B_OK || error == B_BAD_TEAM_ID);
	if (team > 0)
		EXPECT_TRUE(team_gone(team));

	unlink((fDir + "/log").c_str());
	team_id second = -1;
	ASSERT_EQ(launch_ref(ref, 0, NULL, &second), B_OK);
	EXPECT_GT(second, 0);
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));
}


TEST_F(RosterLaunch, JailStandInYieldsToTheRealTeam)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_SINGLE, "Single");
	entry_ref ref = ref_for(app);

	pid_t standIn = fork();
	ASSERT_GE(standIn, 0);
	if (standIn == 0) {
		for (;;)
			pause();
	}
	gTeams.push_back(standIn);

	uint32 token = 0;
	team_id other = -1;
	ASSERT_EQ(BRoster::Private().AddApplication(
		"application/x-vnd.kanso-roster-single", &ref, B_SINGLE_LAUNCH,
		-1, -1, -1, false, &token, &other), B_OK);
	ASSERT_GT(token, 0u);

	BMessage request(BPrivate::B_REG_SET_THREAD_AND_TEAM);
	ASSERT_EQ(request.AddInt32("token", (int32)token), B_OK);
	ASSERT_EQ(request.AddInt32("team", standIn), B_OK);
	ASSERT_EQ(request.AddInt32("thread", standIn), B_OK);
	BMessage reply;
	ASSERT_EQ(BRoster::Private().SendTo(&request, &reply, false), B_OK);
	ASSERT_EQ(reply.what, (uint32)BPrivate::B_REG_SUCCESS);

	pid_t child = fork();
	ASSERT_GE(child, 0);
	if (child == 0) {
		execl(app.c_str(), "Single", (char*)NULL);
		_exit(127);
	}
	gTeams.push_back(child);

	ASSERT_TRUE(wait_for(fDir + "/log", "ready ")) << Log();
	app_info info;
	ASSERT_EQ(be_roster->GetAppInfo(&ref, &info), B_OK);
	EXPECT_EQ(info.team, child);

	team_id ignored = -1;
	EXPECT_EQ(be_roster->Launch(&ref, (const BMessage*)NULL, &ignored),
		B_ALREADY_RUNNING);
	std::string log = Log();
	EXPECT_EQ(log.find("ready "), log.rfind("ready ")) << log;
}


TEST_F(RosterLaunch, SingleLaunchSecondSendReachesRunningApp)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_SINGLE, "Single");
	entry_ref ref = ref_for(app);
	team_id team = -1;
	ASSERT_EQ(launch_ref(ref, 0, NULL, &team), B_OK);
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));

	const char* args[] = {"second"};
	team_id ignored = -1;
	EXPECT_EQ(be_roster->Launch(&ref, 1, args, &ignored), B_ALREADY_RUNNING);
	ASSERT_TRUE(wait_for(fDir + "/log", "second"));
	std::string log = Log();
	EXPECT_EQ(log.find("ready "), log.rfind("ready "))
		<< log;
}


TEST_F(RosterLaunch, ExclusiveLaunchStartsOneProcess)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_EXCLUSIVE, "Exclusive");
	entry_ref ref = ref_for(app);
	status_t first = B_ERROR;
	status_t second = B_ERROR;
	team_id teamA = -1;
	team_id teamB = -1;
	std::thread left([&]() {
		const char* args[] = {"left"};
		first = be_roster->Launch(&ref, 1, args, &teamA);
	});
	std::thread right([&]() {
		const char* args[] = {"right"};
		second = be_roster->Launch(&ref, 1, args, &teamB);
	});
	left.join();
	right.join();

	status_t ok = first == B_OK ? first : second;
	status_t other = first == B_OK ? second : first;
	EXPECT_EQ(ok, B_OK);
	EXPECT_EQ(other, B_ALREADY_RUNNING);
	team_id team = first == B_OK ? teamA : teamB;
	if (team > 0)
		gTeams.push_back(team);
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));
	std::string log = Log();
	EXPECT_EQ(log.find("ready "), log.rfind("ready ")) << log;
	EXPECT_NE(log.find("left"), std::string::npos) << log;
	EXPECT_NE(log.find("right"), std::string::npos) << log;
}


TEST_F(RosterLaunch, LaunchSuspendedDoesNotRunUntilResume)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_MULTI, "Multi");
	entry_ref ref = ref_for(app);
	thread_id thread = -1;
	team_id team = -1;
	status_t error = BRoster::Private().Launch(NULL, &ref, NULL, 0, NULL,
		(const char**)environ, &team, &thread, NULL, NULL, true);
	ASSERT_EQ(error, B_OK);
	ASSERT_GT(thread, 0);
	if (team > 0)
		gTeams.push_back(team);
	EXPECT_EQ(access((fDir + "/log").c_str(), F_OK), -1);
	ASSERT_EQ(resume_thread(thread), B_OK);
	ASSERT_TRUE(wait_for(fDir + "/log", "started"));
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));
}


TEST_F(RosterLaunch, SymlinkInUnseenDirectoryLaunches)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_MULTI, "Multi");
	std::string unseen = fDir + "/unseen";
	ASSERT_EQ(mkdir(unseen.c_str(), 0755), 0);
	std::string link = unseen + "/LinkApp";
	ASSERT_EQ(symlink(app.c_str(), link.c_str()), 0);
	entry_ref ref = ref_for(link);
	team_id team = -1;
	ASSERT_EQ(launch_ref(ref, 0, NULL, &team), B_OK);
	EXPECT_GT(team, 0);
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));
}


TEST_F(RosterLaunch, RecentDocumentsAndFoldersOrderLimitPersist)
{
	const char* sig = "application/x-vnd.kanso-recent";
	std::string older = fDir + "/older";
	std::string newer = fDir + "/newer";
	FILE* file = fopen(older.c_str(), "w");
	ASSERT_NE(file, nullptr);
	fputs("older", file);
	fclose(file);
	file = fopen(newer.c_str(), "w");
	ASSERT_NE(file, nullptr);
	fputs("newer", file);
	fclose(file);
	entry_ref olderRef = ref_for(older);
	entry_ref newerRef = ref_for(newer);
	be_roster->AddToRecentDocuments(&olderRef, sig);
	be_roster->AddToRecentDocuments(&newerRef, sig);

	std::string folderA = fDir + "/folderA";
	std::string folderB = fDir + "/folderB";
	ASSERT_EQ(mkdir(folderA.c_str(), 0755), 0);
	ASSERT_EQ(mkdir(folderB.c_str(), 0755), 0);
	entry_ref folderARef = ref_for(folderA);
	entry_ref folderBRef = ref_for(folderB);
	be_roster->AddToRecentFolders(&folderARef, sig);
	be_roster->AddToRecentFolders(&folderBRef, sig);

	BMessage documents;
	be_roster->GetRecentDocuments(&documents, 10, (const char*)NULL,
		(const char*)NULL);
	ASSERT_EQ(ref_count(documents), 2);
	EXPECT_EQ(ref_name_at(documents, 0), "newer");
	EXPECT_EQ(ref_name_at(documents, 1), "older");

	BMessage folders;
	be_roster->GetRecentFolders(&folders, 10, (const char*)NULL);
	ASSERT_EQ(ref_count(folders), 2);
	EXPECT_EQ(ref_name_at(folders, 0), "folderB");
	EXPECT_EQ(ref_name_at(folders, 1), "folderA");

	std::vector<entry_ref> many;
	for (int i = 0; i < 101; i++) {
		char name[32];
		snprintf(name, sizeof(name), "doc-%03d", i);
		std::string path = fDir + "/" + name;
		file = fopen(path.c_str(), "w");
		ASSERT_NE(file, nullptr);
		fputs("x", file);
		fclose(file);
		entry_ref ref = ref_for(path);
		many.push_back(ref);
		be_roster->AddToRecentDocuments(&many.back(), sig);
	}

	BMessage capped;
	be_roster->GetRecentDocuments(&capped, 200, (const char*)NULL,
		(const char*)NULL);
	ASSERT_EQ(ref_count(capped), 100);
	EXPECT_EQ(ref_name_at(capped, 0), "doc-100");
	bool sawFirst = false;
	for (int32 i = 0; i < ref_count(capped); i++) {
		if (ref_name_at(capped, i) == "doc-000")
			sawFirst = true;
	}
	EXPECT_FALSE(sawFirst);

	std::string saved = fDir + "/RosterSettings";
	BRoster::Private().SaveRecentLists(saved.c_str());
	BRoster::Private().ClearRecentDocuments();
	BRoster::Private().ClearRecentFolders();
	BMessage cleared;
	be_roster->GetRecentDocuments(&cleared, 10, (const char*)NULL,
		(const char*)NULL);
	EXPECT_EQ(ref_count(cleared), 0);

	BRoster::Private().LoadRecentLists(saved.c_str());
	BMessage restored;
	be_roster->GetRecentDocuments(&restored, 5, (const char*)NULL,
		(const char*)NULL);
	ASSERT_GE(ref_count(restored), 2);
	EXPECT_EQ(ref_name_at(restored, 0), "doc-100");
	BMessage restoredFolders;
	be_roster->GetRecentFolders(&restoredFolders, 10, (const char*)NULL);
	ASSERT_EQ(ref_count(restoredFolders), 2);
	EXPECT_EQ(ref_name_at(restoredFolders, 0), "folderB");
}


TEST_F(RosterLaunch, RecentAppsExcludeSystemAndCapAtLimit)
{
	BRoster::Private roster;
	roster.AddToRecentApps("application/x-vnd.kanso-zeta");
	roster.AddToRecentApps("application/x-vnd.Kanso-FileManager");
	roster.AddToRecentApps("application/x-vnd.Be-TSKB");
	roster.AddToRecentApps("application/x-vnd.kanso-alpha");
	for (int i = 0; i < 101; i++) {
		char sig[64];
		snprintf(sig, sizeof(sig), "application/x-vnd.kanso-app-%03d", i);
		roster.AddToRecentApps(sig);
	}

	std::string saved = fDir + "/RosterApps";
	roster.SaveRecentLists(saved.c_str());
	std::string text = read_file(saved);
	EXPECT_EQ(text.find("application/x-vnd.Kanso-FileManager"), std::string::npos);
	EXPECT_EQ(text.find("application/x-vnd.Be-TSKB"), std::string::npos);
	EXPECT_EQ(text.find("application/x-vnd.kanso-zeta"), std::string::npos);
	EXPECT_EQ(text.find("application/x-vnd.kanso-alpha"), std::string::npos);
	EXPECT_EQ(count_lines_with(text, "RecentApp "), 100);
	EXPECT_NE(text.find("RecentApp application/x-vnd.kanso-app-100"),
		std::string::npos);
	EXPECT_EQ(text.find("application/x-vnd.kanso-app-000"), std::string::npos);
	size_t newest = text.find("application/x-vnd.kanso-app-100");
	size_t older = text.find("application/x-vnd.kanso-app-099");
	ASSERT_NE(newest, std::string::npos);
	ASSERT_NE(older, std::string::npos);
	EXPECT_LT(newest, older);

	roster.ClearRecentApps();
	roster.LoadRecentLists(saved.c_str());
	roster.SaveRecentLists((fDir + "/RosterAppsReloaded").c_str());
	std::string again = read_file(fDir + "/RosterAppsReloaded");
	EXPECT_EQ(count_lines_with(again, "RecentApp "), 100);
	EXPECT_LT(again.find("application/x-vnd.kanso-app-100"),
		again.find("application/x-vnd.kanso-app-099"));
}


TEST_F(RosterLaunch, DeskbarProtocolFromAnotherProcess)
{
	std::string app = copy_app(fDir, DESKBAR_PROTO, "DeskbarProto");
	entry_ref ref = ref_for(app);
	team_id team = -1;
	ASSERT_EQ(launch_ref(ref, 0, NULL, &team), B_OK);
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));

	BDeskbar deskbar;
	ASSERT_TRUE(deskbar.IsRunning());

	bool expanded = false;
	EXPECT_EQ(deskbar.Location(&expanded), B_DESKBAR_RIGHT_TOP);
	EXPECT_TRUE(expanded);

	ASSERT_EQ(deskbar.SetLocation(B_DESKBAR_TOP, false), B_OK);
	ASSERT_TRUE(wait_for(fDir + "/log", "mini absent"));

	expanded = true;
	EXPECT_EQ(deskbar.Location(&expanded), B_DESKBAR_TOP);
	EXPECT_FALSE(expanded);
	EXPECT_FALSE(deskbar.IsExpanded());

	ASSERT_EQ(deskbar.Expand(true), B_OK);
	EXPECT_TRUE(deskbar.IsExpanded());

	EXPECT_EQ(deskbar.CountItems(), 1u);
	EXPECT_TRUE(deskbar.HasItem("Clock"));
	EXPECT_TRUE(deskbar.HasItem((int32)1));
	EXPECT_FALSE(deskbar.HasItem("Missing"));

	ASSERT_EQ(deskbar.RemoveItem((int32)1), B_OK);
	EXPECT_EQ(deskbar.CountItems(), 0u);
	EXPECT_FALSE(deskbar.HasItem((int32)1));

	EXPECT_EQ(deskbar.Frame(), BRect(0, 0, 100, 20));
	EXPECT_EQ(Log().find("mini 0"), std::string::npos);
	EXPECT_EQ(Log().find("mini 1"), std::string::npos);
}


// Screenshot's CLI launches its GUI with the whole screen archived in the
// launch message (several MB). The message must reach the new app, and
// Launch must return, whatever its size.
static void
launch_with_blob(const std::string& dir, size_t bytes, const std::string& log)
{
	std::string app = copy_app(dir, ROSTER_LAUNCH_MULTI, "Multi");
	entry_ref appRef = ref_for(app);
	std::vector<char> data(bytes, 'x');
	BMessage message('blob');
	ASSERT_EQ(message.AddData("blob", B_RAW_TYPE, data.data(), data.size()),
		B_OK);
	team_id team = -1;
	ASSERT_EQ(be_roster->Launch(&appRef, &message, &team), B_OK);
	ASSERT_GT(team, 0);
	gTeams.push_back(team);
	std::string needle = "blob " + std::to_string(bytes);
	ASSERT_TRUE(wait_for(log, needle.c_str()));
	EXPECT_TRUE(wait_for(log, "ready "));
}


TEST_F(RosterLaunch, LaunchWithSmallMessageDelivers)
{
	launch_with_blob(fDir, 1024, fDir + "/log");
}


TEST_F(RosterLaunch, LaunchWithScreenSizedMessageDelivers)
{
	launch_with_blob(fDir, 1920 * 1080 * 4, fDir + "/log");
}


// B_REG_OPEN_URL: the registrar hands an http link to the running
// preferred app as argv. The caller never launches anything itself.
TEST_F(RosterLaunch, OpenUrlReachesPreferredApp)
{
	std::string app = copy_app(fDir, ROSTER_LAUNCH_SINGLE, "Single");
	entry_ref ref = ref_for(app);
	BMimeType appType("application/x-vnd.kanso-roster-single");
	if (!appType.IsInstalled())
		ASSERT_EQ(appType.Install(), B_OK);
	ASSERT_EQ(appType.SetAppHint(&ref), B_OK);
	BMimeType urlType("application/x-vnd.Be.URL.http");
	if (!urlType.IsInstalled())
		ASSERT_EQ(urlType.Install(), B_OK);
	ASSERT_EQ(urlType.SetPreferredApp("application/x-vnd.kanso-roster-single"),
		B_OK);

	team_id team = -1;
	ASSERT_EQ(launch_ref(ref, 0, NULL, &team), B_OK);
	ASSERT_TRUE(wait_for(fDir + "/log", "ready "));

	ASSERT_EQ(be_roster->OpenURL("http://example.com/kanso-open"), B_OK);
	ASSERT_TRUE(wait_for(fDir + "/log", "http://example.com/kanso-open"));
	std::string log = Log();
	EXPECT_EQ(log.find("ready "), log.rfind("ready ")) << log;
}


// Only http, https and mailto, as one clean argument.
TEST_F(RosterLaunch, OpenUrlRefusesOtherText)
{
	const char* refused[] = {
		"file:///etc/passwd",
		"javascript:alert(1)",
		"-profile /tmp",
		"https://a b",
		"https://a\nb",
		"HTTP//no-colon",
		"",
	};
	for (const char* url : refused)
		EXPECT_EQ(be_roster->OpenURL(url), B_BAD_VALUE) << url;
	std::string huge = "https://" + std::string(9000, 'a');
	EXPECT_EQ(be_roster->OpenURL(huge.c_str()), B_BAD_VALUE);
	EXPECT_EQ(be_roster->OpenURL(NULL), B_BAD_VALUE);
}
