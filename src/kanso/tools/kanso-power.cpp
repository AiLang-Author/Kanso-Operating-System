/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 *
 * Power profiles. "kanso-power --serve" runs as root, applies the saved
 * profile at boot and changes it for the account on the screen. Without
 * --serve it is the client:
 *
 *   kanso-power                    show the settings
 *   kanso-power profile low|balanced|performance
 *   kanso-power idle deep|shallow
 *
 * The socket takes one line and answers with "key=value" lines, or with
 * "ERR <reason>".
 */
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <kanso/SystemSettings.h>

namespace {

// Idle states that take longer than this to leave are the "deep" ones.
const long kDeepLatencyUs = 10;
// How far low power lowers the top speed when the processor cannot weigh
// speed against power itself.
const double kLowPowerSpeed = 0.6;
// A laptop's profile driver can load after the service has started.
const int kRecheckMs = 10000;
const int kRechecks = 12;
const size_t kMaxRequest = 64;

std::string gRoot;		// "" or a test directory that stands in for /
std::string gSocket = "kanso/power";
// A database error keeps the running choice and refuses the next save.
bool gHold = false;

struct Settings {
	std::string profile = "balanced";
	std::string idle = "deep";
};

std::string
Read(const std::string& path)
{
	std::ifstream file(gRoot + path);
	std::string line;
	std::getline(file, line);
	return line;
}

bool
Exists(const std::string& path)
{
	return access((gRoot + path).c_str(), F_OK) == 0;
}

bool
Write(const std::string& path, const std::string& value)
{
	int fd = open((gRoot + path).c_str(), O_WRONLY | O_CLOEXEC | O_TRUNC);
	if (fd < 0)
		return false;
	ssize_t written = write(fd, value.data(), value.size());
	int error = errno;
	close(fd);
	if (written == static_cast<ssize_t>(value.size()))
		return true;
	fprintf(stderr, "kanso-power: %s = %s: %s\n", path.c_str(), value.c_str(),
		strerror(error));
	return false;
}

std::vector<std::string>
Words(const std::string& text)
{
	std::istringstream stream(text);
	std::vector<std::string> words;
	std::string word;
	while (stream >> word)
		words.push_back(word);
	return words;
}

// The first of the wanted words that is on offer, or "".
std::string
Pick(const std::vector<std::string>& offered,
	std::initializer_list<const char*> wanted)
{
	for (const char* word : wanted) {
		if (std::find(offered.begin(), offered.end(), word) != offered.end())
			return word;
	}
	return "";
}

// Entries of a directory that are the prefix and a number, as full paths.
std::vector<std::string>
Numbered(const std::string& directory, const std::string& prefix)
{
	std::vector<std::string> found;
	std::error_code error;
	std::filesystem::directory_iterator it(gRoot + directory, error), end;
	for (; !error && it != end; it.increment(error)) {
		std::string name = it->path().filename().string();
		if (name.size() > prefix.size()
			&& name.compare(0, prefix.size(), prefix) == 0
			&& name.find_first_not_of("0123456789", prefix.size())
				== std::string::npos)
			found.push_back(directory + "/" + name);
	}
	std::sort(found.begin(), found.end());
	return found;
}

const char kCpu[] = "/sys/devices/system/cpu";
const char kPlatform[] = "/sys/firmware/acpi/platform_profile";

std::vector<std::string>
Policies()
{
	return Numbered(std::string(kCpu) + "/cpufreq", "policy");
}

// The speed low power stops at: the fastest step up to kLowPowerSpeed.
std::string
LowPowerSpeed(const std::string& policy)
{
	long top = atol(Read(policy + "/cpuinfo_max_freq").c_str());
	long bottom = atol(Read(policy + "/cpuinfo_min_freq").c_str());
	long limit = static_cast<long>(top * kLowPowerSpeed);
	std::vector<std::string> steps
		= Words(Read(policy + "/scaling_available_frequencies"));
	if (steps.empty())
		return std::to_string(std::max(limit, bottom));
	long best = bottom;
	for (const std::string& step : steps) {
		long speed = atol(step.c_str());
		if (speed <= limit)
			best = std::max(best, speed);
	}
	return std::to_string(best);
}

bool
ApplyPolicy(const std::string& policy, const std::string& profile)
{
	std::vector<std::string> governors
		= Words(Read(policy + "/scaling_available_governors"));
	std::string scaling = Pick(governors, {"schedutil", "ondemand", "conservative"});

	if (scaling.empty()) {
		// intel_pstate and amd_pstate in active mode: the processor picks the
		// speed, and "powersave" only means that it is allowed to.
		bool ok = Write(policy + "/scaling_governor",
			profile == "performance" ? "performance" : "powersave");
		std::vector<std::string> hints
			= Words(Read(policy + "/energy_performance_available_preferences"));
		std::string hint;
		if (profile == "low")
			hint = Pick(hints, {"power", "balance_power"});
		else if (profile == "balanced")
			hint = Pick(hints, {"balance_performance", "default"});
		// The performance governor sets its own hint and refuses others.
		if (!hint.empty())
			ok = Write(policy + "/energy_performance_preference", hint) && ok;
		return ok;
	}

	std::string governor = scaling;
	if (profile == "performance")
		governor = Pick(governors, {"performance", "schedutil", "ondemand"});
	bool ok = Write(policy + "/scaling_governor", governor);
	std::string top = profile == "low"
		? LowPowerSpeed(policy) : Read(policy + "/cpuinfo_max_freq");
	return Write(policy + "/scaling_max_freq", top) && ok;
}

bool
ApplyProfile(const std::string& profile)
{
	bool ok = true;

	// Boost first: it changes the top speed the policies report.
	const std::string boost = std::string(kCpu) + "/cpufreq/boost";
	const std::string noTurbo = std::string(kCpu) + "/intel_pstate/no_turbo";
	const bool low = profile == "low";
	if (Exists(boost))
		ok = Write(boost, low ? "0" : "1") && ok;
	if (Exists(noTurbo))
		ok = Write(noTurbo, low ? "1" : "0") && ok;

	for (const std::string& policy : Policies())
		ok = ApplyPolicy(policy, profile) && ok;

	if (Exists(kPlatform)) {
		std::vector<std::string> choices
			= Words(Read(std::string(kPlatform) + "_choices"));
		std::string choice;
		if (low)
			choice = Pick(choices, {"low-power", "quiet", "cool"});
		else if (profile == "balanced")
			choice = Pick(choices, {"balanced"});
		else
			choice = Pick(choices, {"performance", "balanced-performance"});
		if (!choice.empty())
			ok = Write(kPlatform, choice) && ok;
	}
	return ok;
}

std::vector<std::string>
DeepStates()
{
	std::vector<std::string> deep;
	for (const std::string& cpu : Numbered(kCpu, "cpu")) {
		for (const std::string& state : Numbered(cpu + "/cpuidle", "state")) {
			if (atol(Read(state + "/latency").c_str()) > kDeepLatencyUs)
				deep.push_back(state);
		}
	}
	return deep;
}

bool
ApplyIdle(const std::string& idle)
{
	bool ok = true;
	for (const std::string& state : DeepStates())
		ok = Write(state + "/disable", idle == "deep" ? "0" : "1") && ok;
	return ok;
}

bool
CanSetProfile()
{
	return !Policies().empty() || Exists(kPlatform);
}

bool
ValidProfile(const std::string& name)
{
	return name == "low" || name == "balanced" || name == "performance";
}

bool
ValidIdle(const std::string& name)
{
	return name == "deep" || name == "shallow";
}

// ---- service

const char kStateFile[] = "/data/kanso/power";

// The --root tests keep the file. A real start, and a test that sets
// KANSO_POWER_NODES, uses the system node.
bool
NodeStore()
{
	const char* force = getenv("KANSO_POWER_NODES");
	if (force != NULL && force[0] == '1' && force[1] == '\0')
		return true;
	return gRoot.empty();
}

Settings
ParseSettings(const std::string& text)
{
	Settings settings;
	std::istringstream input(text);
	std::string line;
	while (std::getline(input, line)) {
		if (line.compare(0, 8, "profile=") == 0 && ValidProfile(line.substr(8)))
			settings.profile = line.substr(8);
		else if (line.compare(0, 5, "idle=") == 0 && ValidIdle(line.substr(5)))
			settings.idle = line.substr(5);
	}
	return settings;
}

bool
ReadWhole(const std::string& path, std::string* text)
{
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	char buffer[512];
	std::string got;
	ssize_t n;
	while ((n = read(fd, buffer, sizeof(buffer))) > 0)
		got.append(buffer, (size_t)n);
	close(fd);
	if (n < 0)
		return false;
	*text = got;
	return true;
}

bool
SaveSettingsFile(const Settings& settings)
{
	const std::string path = gRoot + kStateFile;
	const std::string fresh = path + ".new";
	std::error_code error;
	std::filesystem::create_directories(gRoot + "/data/kanso", error);
	{
		std::ofstream file(fresh, std::ios::trunc);
		file << "profile=" << settings.profile << "\nidle=" << settings.idle
			<< "\n";
		file.flush();
		if (!file)
			return false;
	}
	return rename(fresh.c_str(), path.c_str()) == 0;
}

bool
SaveSettingsNode(const Settings& settings)
{
	std::string text = "profile=" + settings.profile + "\nidle="
		+ settings.idle + "\n";
	std::string error;
	if (kanso::SystemSettings::Put("system", "power", "profile", false, text,
			&error) != kanso::SettingsAnswer::kValue) {
		fprintf(stderr, "kanso-power: settings were not saved (%s)\n",
			error.c_str());
		return false;
	}
	std::string back;
	if (kanso::SystemSettings::Get("system", "power", "profile", &back, &error)
			!= kanso::SettingsAnswer::kValue || back != text) {
		fprintf(stderr, "kanso-power: settings did not read back\n");
		return false;
	}
	// A confirmed node replaces the file. A leftover file would be imported
	// again at the next start and undo this save.
	unlink((gRoot + kStateFile).c_str());
	return true;
}

// Read the old file, write the node, read it back, and only then delete.
// On any doubt the file stays and the save is refused.
bool
ImportPowerFile(const std::string& text)
{
	std::string error;
	if (kanso::SystemSettings::Put("system", "power", "profile", false, text,
			&error) != kanso::SettingsAnswer::kValue) {
		fprintf(stderr, "kanso-power: kept %s (%s)\n", kStateFile,
			error.c_str());
		return false;
	}
	std::string back;
	if (kanso::SystemSettings::Get("system", "power", "profile", &back, &error)
			!= kanso::SettingsAnswer::kValue || back != text) {
		fprintf(stderr, "kanso-power: kept %s\n", kStateFile);
		kanso::SystemSettings::Delete("system", "power", "profile", &error);
		return false;
	}
	if (unlink((gRoot + kStateFile).c_str()) != 0) {
		fprintf(stderr, "kanso-power: kept %s\n", kStateFile);
		return false;
	}
	return true;
}

Settings
LoadSettings()
{
	std::string file;
	bool haveFile = ReadWhole(gRoot + kStateFile, &file);
	if (!NodeStore()) {
		gHold = false;
		return haveFile ? ParseSettings(file) : Settings();
	}
	if (haveFile) {
		if (!ImportPowerFile(file)) {
			gHold = true;
			return ParseSettings(file);
		}
		gHold = false;
		return ParseSettings(file);
	}
	std::string text;
	std::string error;
	kanso::SettingsAnswer answer = kanso::SystemSettings::Get(
		"system", "power", "profile", &text, &error);
	if (answer == kanso::SettingsAnswer::kError) {
		fprintf(stderr, "kanso-power: settings unreadable (%s)\n",
			error.c_str());
		gHold = true;
		return Settings();
	}
	gHold = false;
	if (answer == kanso::SettingsAnswer::kNone)
		return Settings();
	return ParseSettings(text);
}

bool
SaveSettings(const Settings& settings)
{
	if (gHold)
		return false;
	if (!NodeStore())
		return SaveSettingsFile(settings);
	return SaveSettingsNode(settings);
}

std::string
Describe(const Settings& settings)
{
	std::string text;
	if (CanSetProfile())
		text += "profile=" + settings.profile + "\n";
	if (!DeepStates().empty())
		text += "idle=" + settings.idle + "\n";
	std::vector<std::string> policies = Policies();
	if (!policies.empty()) {
		text += "driver=" + Read(policies[0] + "/scaling_driver") + "\n";
		text += "governor=" + Read(policies[0] + "/scaling_governor") + "\n";
		text += "min_khz=" + Read(policies[0] + "/cpuinfo_min_freq") + "\n";
		text += "max_khz=" + Read(policies[0] + "/scaling_max_freq") + "\n";
	}
	std::string states;
	for (const std::string& state
			: Numbered(std::string(kCpu) + "/cpu0/cpuidle", "state"))
		states += (states.empty() ? "" : " ") + Read(state + "/name");
	if (!states.empty())
		text += "idle_states=" + states + "\n";
	return text.empty() ? "none=1\n" : text;
}

// A jailed store app runs as the person at the screen and shares the
// abstract sockets. kanso-jaild names its cgroups jail-*. A program that
// cannot be read counts as jailed.
bool
InJail(pid_t pid)
{
	std::ifstream file(gRoot + "/proc/" + std::to_string(pid) + "/cgroup");
	std::string line;
	return !std::getline(file, line) || line.find("/jail-") != std::string::npos;
}

// Root, and the account whose session is on the screen.
bool
Allowed(int client)
{
	ucred peer;
	socklen_t size = sizeof(peer);
	if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0
		|| InJail(peer.pid)) {
		return false;
	}
	if (peer.uid == 0 || peer.uid == geteuid())
		return true;
	std::ifstream file(gRoot + "/run/kanso/active-uid");
	unsigned long active = 0;
	return (file >> active) && active != 0 && active == peer.uid;
}

std::string
Handle(const std::string& request, bool allowed, Settings& settings)
{
	std::vector<std::string> words = Words(request);
	if (words.size() == 1 && words[0] == "get")
		return Describe(settings);
	if (words.size() != 2)
		return "ERR bad request\n";
	if (!allowed)
		return "ERR only the person at the screen can change this\n";

	Settings wanted = settings;
	bool applied;
	if (words[0] == "profile" && ValidProfile(words[1])) {
		if (!CanSetProfile())
			return "ERR this computer has no power profiles\n";
		wanted.profile = words[1];
		applied = ApplyProfile(wanted.profile);
	} else if (words[0] == "idle" && ValidIdle(words[1])) {
		if (DeepStates().empty())
			return "ERR this computer has no deep idle states\n";
		wanted.idle = words[1];
		applied = ApplyIdle(wanted.idle);
	} else
		return "ERR bad request\n";

	if (!applied) {
		// Do not leave half of the new setting behind.
		ApplyProfile(settings.profile);
		ApplyIdle(settings.idle);
		return "ERR the computer refused the setting\n";
	}
	settings = wanted;
	if (!SaveSettings(settings))
		return "ERR it is set, but could not be saved for the next start\n";
	return Describe(settings);
}

socklen_t
SocketAddress(sockaddr_un& address)
{
	// An abstract name: a leading zero byte and no file.
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	size_t length = std::min(gSocket.size(), sizeof(address.sun_path) - 1);
	memcpy(address.sun_path + 1, gSocket.data(), length);
	return static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + length);
}

void
SetTimeout(int fd)
{
	timeval limit = {2, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
}

int
Serve()
{
	signal(SIGPIPE, SIG_IGN);
	int server = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	sockaddr_un address;
	socklen_t size = SocketAddress(address);
	if (server < 0
		|| bind(server, reinterpret_cast<sockaddr*>(&address), size) != 0
		|| listen(server, 8) != 0) {
		perror("kanso-power: socket");
		return 1;
	}

	Settings settings = LoadSettings();
	ApplyProfile(settings.profile);
	ApplyIdle(settings.idle);
	bool hadPlatform = Exists(kPlatform);
	int rechecks = kRechecks;

	for (;;) {
		pollfd waiting = {server, POLLIN, 0};
		int ready = poll(&waiting, 1,
			hadPlatform || rechecks <= 0 ? -1 : kRecheckMs);
		if (ready == 0)
			rechecks--;
		if (ready < 0 && errno != EINTR)
			return 1;
		if (!hadPlatform && Exists(kPlatform)) {
			hadPlatform = true;
			ApplyProfile(settings.profile);
		}
		if (ready <= 0)
			continue;
		int client = accept4(server, nullptr, nullptr, SOCK_CLOEXEC);
		if (client < 0)
			continue;
		SetTimeout(client);
		char buffer[kMaxRequest];
		ssize_t length = recv(client, buffer, sizeof(buffer), 0);
		if (length > 0) {
			std::string request(buffer, static_cast<size_t>(length));
			std::string reply = Handle(request.substr(0, request.find('\n')),
				Allowed(client), settings);
			send(client, reply.data(), reply.size(), MSG_NOSIGNAL);
		}
		close(client);
	}
}

int
Ask(const std::string& request)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	sockaddr_un address;
	socklen_t size = SocketAddress(address);
	if (fd < 0
		|| connect(fd, reinterpret_cast<sockaddr*>(&address), size) != 0) {
		perror("kanso-power: the power service does not answer");
		return 1;
	}
	SetTimeout(fd);
	std::string line = request + "\n";
	if (send(fd, line.data(), line.size(), MSG_NOSIGNAL) < 0) {
		perror("kanso-power");
		return 1;
	}
	std::string reply;
	char buffer[512];
	ssize_t length;
	while ((length = recv(fd, buffer, sizeof(buffer), 0)) > 0)
		reply.append(buffer, static_cast<size_t>(length));
	close(fd);
	bool failed = reply.empty() || reply.compare(0, 4, "ERR ") == 0;
	fputs(reply.c_str(), failed ? stderr : stdout);
	return failed ? 1 : 0;
}

}  // namespace


int
main(int argc, char** argv)
{
	bool serve = false;
	std::string request;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--serve") == 0)
			serve = true;
		else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc)
			gRoot = argv[++i];
		else if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc)
			gSocket = argv[++i];
		else
			request += (request.empty() ? "" : " ") + std::string(argv[i]);
	}
	if (serve)
		return Serve();
	return Ask(request.empty() ? "get" : request);
}
