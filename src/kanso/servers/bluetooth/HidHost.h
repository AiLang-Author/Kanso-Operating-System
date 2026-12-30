#ifndef KANSO_HID_HOST_H
#define KANSO_HID_HOST_H

#include "BondStore.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>

// Joins paired controllers, keyboards and mice to the kernel's hidp driver,
// which makes them /dev/input nodes. A device either calls in, when it is
// switched on, or is dialled after pairing and from the preflet.
class HidHost {
public:
	explicit					HidHost(BondStore* store);

			void				Start();
			void				Connect(const std::string& address);
			// The last outcome, once.
			std::string			TakeNote();

private:
			void				ListenLoop();
			void				DialLoop();
			void				Dial(const std::string& address);
			bool				Learn(Bond* bond);
			bool				Attach(const Bond& bond, int control,
									int interrupt);
			void				Note(const std::string& text);

			BondStore*			fStore;
			std::mutex			fLock;
			std::condition_variable fWake;
			std::deque<std::string> fQueue;
			std::string			fNote;
			bool				fStarted;
};

// A listening socket. Without paired, any device may call.
int ListenL2cap(uint16 psm, bool paired);
int AcceptL2cap(int listener, std::string* address);
// Opens an encrypted channel to a paired device. -1 when that fails.
int DialL2cap(const std::string& address, uint16 psm);

#endif
