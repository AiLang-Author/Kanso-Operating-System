/*
 * The clock of this PC, set from the network when it connects.
 */
#ifndef KANSO_NETWORK_TIME_H
#define KANSO_NETWORK_TIME_H

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <stdint.h>

namespace kanso {

struct TimeChoice {
	bool						sync = true;
	// None means the ones that come with Kanso.
	std::vector<std::string>	servers;
};

std::string	TimeNode(const TimeChoice& choice);
bool		ReadTimeNode(const std::string& text, TimeChoice* choice);
// A host name or an address.
bool		ValidTimeServer(const std::string& text);

// Asks one server how far this clock is off, in nanoseconds. Empty: good.
std::string	AskTime(const std::string& server, const char* port,
				int64_t* offset);
// Moves the system clock and sets the hardware clock. Empty: good.
std::string	MoveClock(int64_t offset);


class NetworkTime {
public:
	struct State {
		bool					known = false;
		TimeChoice				choice;
		bool					running = false;
		// Of the last try. Empty when it worked or none was made.
		std::string				error;
	};

								~NetworkTime();

			void				Set(const TimeChoice& choice);
			// There are name servers. Returns at once.
			void				Connected();
			// For the button in Settings, whatever the choice is.
			void				Now();
			State				Get();

private:
			void				Start();
			void				Work();

			std::mutex			fLock;
			std::condition_variable fWake;
			std::thread			fThread;
			State				fState;
			bool				fNow = false;
			bool				fConnected = false;
			bool				fStop = false;
			int					fTries = 0;
			int64_t				fNext = 0;
			int64_t				fGood = 0;
};

} // namespace kanso

#endif
