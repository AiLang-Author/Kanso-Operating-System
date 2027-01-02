#include "NetworkTime.h"

#include <chrono>
#include <sstream>

#include <errno.h>
#include <fcntl.h>
#include <linux/rtc.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

namespace kanso {
namespace {

const char* kHead = "clock 1";
const char* kServers[] = {"pool.ntp.org", "de.pool.ntp.org", "time.nist.gov"};
const int64_t kSecond = 1000000000;
// From 1900, where NTP starts, to 1970.
const int64_t kEpoch = 2208988800LL;
// A PC that stays on is asked about again at the next connection after this.
const int64_t kFresh = 6 * 3600;
const int kWaits[] = {5, 15, 60, 300};


int64_t
Clock(clockid_t id)
{
	struct timespec now;
	clock_gettime(id, &now);
	return now.tv_sec * kSecond + now.tv_nsec;
}


uint32_t
Word(const unsigned char* at)
{
	return (uint32_t)at[0] << 24 | at[1] << 16 | at[2] << 8 | at[3];
}


int64_t
Stamp(const unsigned char* at)
{
	int64_t seconds = Word(at);
	// The count starts again in 2036.
	if (seconds < 0x80000000LL)
		seconds += 0x100000000LL;
	return (seconds - kEpoch) * kSecond
		+ (int64_t)(((uint64_t)Word(at + 4) * kSecond) >> 32);
}

} // namespace


std::string
TimeNode(const TimeChoice& choice)
{
	std::string text = std::string(kHead) + "\nsync="
		+ (choice.sync ? "1" : "0") + "\n";
	for (const std::string& server : choice.servers)
		text += "server=" + server + "\n";
	return text;
}


bool
ReadTimeNode(const std::string& text, TimeChoice* choice)
{
	std::istringstream lines(text);
	std::string line;
	if (!std::getline(lines, line) || line != kHead)
		return false;
	TimeChoice read;
	while (std::getline(lines, line)) {
		if (line == "sync=1" || line == "sync=0")
			read.sync = line == "sync=1";
		else if (line.compare(0, 7, "server=") == 0
			&& ValidTimeServer(line.substr(7)))
			read.servers.push_back(line.substr(7));
		else
			return false;
	}
	*choice = read;
	return true;
}


bool
ValidTimeServer(const std::string& text)
{
	return !text.empty() && text.size() <= 253 && text[0] != '-'
		&& text[0] != '.' && text.find_first_not_of(
			"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
			".-:") == std::string::npos;
}


std::string
AskTime(const std::string& server, const char* port, int64_t* offset)
{
	struct addrinfo hints = {};
	hints.ai_socktype = SOCK_DGRAM;
	struct addrinfo* list = NULL;
	if (getaddrinfo(server.c_str(), port, &hints, &list) != 0)
		return server + " was not found";
	std::string error = server + " did not answer";
	int tries = 0;
	for (struct addrinfo* at = list; at != NULL && tries < 2;
			at = at->ai_next) {
		int fd = socket(at->ai_family, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		if (fd < 0)
			continue;
		// Connected: only this server's answers arrive.
		if (connect(fd, at->ai_addr, at->ai_addrlen) != 0) {
			close(fd);
			continue;
		}
		tries++;
		unsigned char packet[48] = {0x23};
		// A random number in place of the time. The answer repeats it, so one
		// that was made up by somebody else shows.
		unsigned char token[8];
		if (getrandom(token, sizeof(token), 0) != sizeof(token)) {
			close(fd);
			break;
		}
		memcpy(packet + 40, token, sizeof(token));
		int64_t sent = Clock(CLOCK_REALTIME);
		int64_t start = Clock(CLOCK_MONOTONIC);
		bool good = false;
		if (send(fd, packet, sizeof(packet), MSG_NOSIGNAL) == sizeof(packet)) {
			while (!good) {
				int left = 3000 - (int)((Clock(CLOCK_MONOTONIC) - start)
					/ 1000000);
				struct pollfd wait = {fd, POLLIN, 0};
				if (left <= 0 || poll(&wait, 1, left) <= 0)
					break;
				ssize_t got = recv(fd, packet, sizeof(packet), 0);
				if (got < 0)
					break;
				good = got == sizeof(packet)
					&& memcmp(packet + 24, token, sizeof(token)) == 0;
			}
		}
		int64_t took = Clock(CLOCK_MONOTONIC) - start;
		close(fd);
		if (!good)
			continue;
		if ((packet[0] & 7) != 4 || (packet[0] >> 6) == 3 || packet[1] == 0
			|| packet[1] > 15 || Word(packet + 40) == 0) {
			error = server + " does not know the time";
			continue;
		}
		*offset = ((Stamp(packet + 32) - sent)
			+ (Stamp(packet + 40) - (sent + took))) / 2;
		error.clear();
		break;
	}
	freeaddrinfo(list);
	return error;
}


std::string
MoveClock(int64_t offset)
{
	int64_t now = Clock(CLOCK_REALTIME) + offset;
	// 2024 to 2099, as in ClockSet.ailang.
	if (now < 1704067200LL * kSecond || now >= 4102444800LL * kSecond)
		return "the server's time cannot be right";
	// Less than that is not worth a jump.
	if (offset > kSecond / 20 || offset < -kSecond / 20) {
		struct timespec set = {(time_t)(now / kSecond), (long)(now % kSecond)};
		if (clock_settime(CLOCK_REALTIME, &set) != 0)
			return strerror(errno);
	}
	// In UTC. A PC without one still has the right time until it is off.
	int fd = open("/dev/rtc0", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		time_t seconds = (time_t)((now + kSecond / 2) / kSecond);
		struct tm parts;
		gmtime_r(&seconds, &parts);
		struct rtc_time rtc = {parts.tm_sec, parts.tm_min, parts.tm_hour,
			parts.tm_mday, parts.tm_mon, parts.tm_year, parts.tm_wday,
			parts.tm_yday, 0};
		ioctl(fd, RTC_SET_TIME, &rtc);
		close(fd);
	}
	return "";
}


NetworkTime::~NetworkTime()
{
	{
		std::lock_guard<std::mutex> guard(fLock);
		fStop = true;
	}
	fWake.notify_all();
	if (fThread.joinable())
		fThread.join();
}


void
NetworkTime::Start()
{
	if (!fThread.joinable())
		fThread = std::thread(&NetworkTime::Work, this);
	fWake.notify_all();
}


void
NetworkTime::Set(const TimeChoice& choice)
{
	std::lock_guard<std::mutex> guard(fLock);
	fState.known = true;
	fState.choice = choice;
	if (fConnected)
		Start();
}


void
NetworkTime::Connected()
{
	std::lock_guard<std::mutex> guard(fLock);
	fConnected = true;
	fTries = 0;
	fNext = 0;
	// Until the choice is known, nobody is asked.
	if (fState.known)
		Start();
}


void
NetworkTime::Now()
{
	std::lock_guard<std::mutex> guard(fLock);
	fNow = true;
	fState.running = true;
	fState.error.clear();
	Start();
}


NetworkTime::State
NetworkTime::Get()
{
	std::lock_guard<std::mutex> guard(fLock);
	return fState;
}


void
NetworkTime::Work()
{
	const char* port = getenv("KANSO_NTP_PORT");
	if (port == NULL || port[0] == '\0')
		port = "123";
	std::unique_lock<std::mutex> guard(fLock);
	while (!fStop) {
		int64_t now = Clock(CLOCK_BOOTTIME) / kSecond;
		bool due = fConnected && fState.known && fState.choice.sync
			&& (fGood == 0 || now - fGood > kFresh);
		if (!fNow && (!due || now < fNext)) {
			if (due)
				fWake.wait_for(guard, std::chrono::seconds(fNext - now));
			else
				fWake.wait(guard);
			continue;
		}
		std::vector<std::string> servers = fState.choice.servers;
		if (servers.empty())
			servers.assign(std::begin(kServers), std::end(kServers));
		fNow = false;
		fState.running = true;
		guard.unlock();
		std::string error;
		for (const std::string& server : servers) {
			int64_t offset = 0;
			error = AskTime(server, port, &offset);
			if (error.empty())
				error = MoveClock(offset);
			if (error.empty())
				break;
			std::lock_guard<std::mutex> again(fLock);
			if (fStop)
				return;
		}
		guard.lock();
		now = Clock(CLOCK_BOOTTIME) / kSecond;
		fState.running = fNow;
		fState.error = error;
		if (error.empty()) {
			fGood = now;
			fTries = 0;
			continue;
		}
		if (fTries < (int)(sizeof(kWaits) / sizeof(kWaits[0])))
			fNext = now + kWaits[fTries++];
		else {
			// Until the next connection.
			fConnected = false;
			fprintf(stderr, "net_server: the clock was not set: %s\n",
				error.c_str());
		}
	}
}

} // namespace kanso
