/*
 * The internet fence of the running jails names the DNS servers and the home
 * network. Both change with the network, so the fence is loaded again then.
 */
#ifndef KANSO_FENCE_REFRESH_H
#define KANSO_FENCE_REFRESH_H

#include <condition_variable>
#include <mutex>
#include <thread>

class FenceRefresh {
public:
								~FenceRefresh();

			// Returns at once. Several calls in a row load it once.
			void				Ask();

private:
			void				Work();

			std::mutex			fLock;
			std::condition_variable fWake;
			std::thread			fThread;
			bool				fAsked = false;
			bool				fStop = false;
};

#endif
