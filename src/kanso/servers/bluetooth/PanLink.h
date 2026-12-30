#ifndef KANSO_PAN_LINK_H
#define KANSO_PAN_LINK_H

#include "BondStore.h"

#include <mutex>
#include <string>

// Uses the internet connection of a paired phone. The kernel's bnep driver
// turns the link into a network interface, and net_server treats that like
// any other: it asks for an address and sets the route.
class PanLink {
public:
	explicit					PanLink(BondStore* store);

			void				Join(const std::string& address);
			void				Leave(const std::string& address);
			bool				IsOn(const std::string& address);
			// The last outcome, once.
			std::string			TakeNote();

private:
			void				_Join(const std::string& address);
			void				_Note(const std::string& text);

			BondStore*			fStore;
			std::mutex			fLock;
			bool				fBusy;
			std::string			fNote;
};

// Asks the other side of a connected channel for its network. 0 when it
// agreed, its refusal code, or -1 when it did not answer.
int BnepJoin(int fd, int timeout);

#endif
