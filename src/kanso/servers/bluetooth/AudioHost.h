#ifndef KANSO_AUDIO_HOST_H
#define KANSO_AUDIO_HOST_H

#include "BondStore.h"

#include <deque>
#include <mutex>
#include <string>

// Connects paired speakers and headsets, and passes each connection to
// bluetooth_audio in the session, which plays to it. Only root may listen
// for a device that calls in, so that is here.
class AudioHost {
public:
	explicit					AudioHost(BondStore* store);
								~AudioHost();

			void				Start();
			void				Connect(const std::string& address);
			// The last outcome, once.
			std::string			TakeNote();

private:
			void				_Serve();
			void				_Dial();
			bool				_Pass(const std::string& address, int channel,
									bool dialled);
			void				_Note(const std::string& text);

			BondStore*			fStore;
			std::mutex			fLock;
			std::deque<std::string> fQueue;
			int					fWake;
			int					fPlayer;
			std::string			fNote;
};

#endif
