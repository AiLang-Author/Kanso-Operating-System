#include "AudioHost.h"

#include "BluetoothAudio.h"
#include "HidHost.h"
#include "ServiceFd.h"

#include <algorithm>
#include <poll.h>
#include <stdio.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <thread>


namespace {

const uint16 kPsmAudio = 25;


std::string
Shown(const Bond& bond)
{
	return bond.name.empty() ? "The speaker" : bond.name;
}

}


AudioHost::AudioHost(BondStore* store)
	:
	fStore(store),
	fWake(eventfd(0, EFD_CLOEXEC)),
	fPlayer(-1)
{
}


AudioHost::~AudioHost()
{
	if (fPlayer >= 0)
		close(fPlayer);
	close(fWake);
}


void
AudioHost::Start()
{
	std::thread(&AudioHost::_Serve, this).detach();
	std::thread(&AudioHost::_Dial, this).detach();
}


void
AudioHost::Connect(const std::string& address)
{
	std::lock_guard<std::mutex> locked(fLock);
	if (std::find(fQueue.begin(), fQueue.end(), address) != fQueue.end())
		return;
	fQueue.push_back(address);
	eventfd_write(fWake, 1);
}


std::string
AudioHost::TakeNote()
{
	std::lock_guard<std::mutex> locked(fLock);
	std::string note;
	note.swap(fNote);
	return note;
}


void
AudioHost::_Note(const std::string& text)
{
	fprintf(stderr, "bluetooth_server: %s\n", text.c_str());
	std::lock_guard<std::mutex> locked(fLock);
	fNote = text;
}


// Gives the channel away. False when nobody is there to play.
bool
AudioHost::_Pass(const std::string& address, int channel, bool dialled)
{
	Bond bond;
	if (!fStore->Find(address, &bond))
		return false;
	// A device tells its name as it connects, and the main thread reads that
	// once a second.
	for (int i = 0; i < 20 && bond.name.empty(); i++) {
		usleep(100000);
		fStore->Find(address, &bond);
	}
	BluetoothAudioChannel message = {};
	snprintf(message.address, sizeof(message.address), "%s", address.c_str());
	snprintf(message.name, sizeof(message.name), "%s", bond.name.c_str());
	message.dialled = dialled ? 1 : 0;
	std::lock_guard<std::mutex> locked(fLock);
	return fPlayer >= 0 && kanso::media::service_send_fds(fPlayer, &message,
		sizeof(message), &channel, 1) == 0;
}


void
AudioHost::_Serve()
{
	int calls = -1;
	int players = -1;
	for (;;) {
		if (calls < 0)
			calls = ListenL2cap(kPsmAudio, true);
		if (players < 0)
			players = kanso::media::service_listen_system(BT_AUDIO_SERVICE);
		int player;
		{
			std::lock_guard<std::mutex> locked(fLock);
			player = fPlayer;
		}
		struct pollfd waiting[3] = {
			{ calls, POLLIN, 0 }, { players, POLLIN, 0 }, { player, POLLIN, 0 }
		};
		// There is no adapter to listen on until its driver is loaded.
		bool missing = calls < 0 || players < 0;
		if (poll(waiting, 3, missing ? 2000 : -1) <= 0)
			continue;

		if (waiting[2].revents != 0) {
			// It never says anything, so it has gone.
			std::lock_guard<std::mutex> locked(fLock);
			close(fPlayer);
			fPlayer = -1;
		}
		if (waiting[1].revents != 0) {
			int fd = accept4(players, NULL, NULL, SOCK_CLOEXEC);
			int process = -1;
			if (fd >= 0
				&& kanso::media::service_peer_session(fd, &process) == 0) {
				close(process);
				std::lock_guard<std::mutex> locked(fLock);
				if (fPlayer >= 0)
					close(fPlayer);
				fPlayer = fd;
			} else if (fd >= 0)
				close(fd);
			else
				sleep(1);
		}
		if (waiting[0].revents != 0) {
			std::string address;
			int fd = AcceptL2cap(calls, &address);
			if (fd >= 0) {
				// Only paired devices get through to somebody.
				_Pass(address, fd, false);
				close(fd);
			} else {
				close(calls);
				calls = -1;
				sleep(1);
			}
		}
	}
}


void
AudioHost::_Dial()
{
	for (;;) {
		eventfd_t count;
		if (eventfd_read(fWake, &count) != 0) {
			sleep(1);
			continue;
		}
		for (;;) {
			std::string address;
			{
				std::lock_guard<std::mutex> locked(fLock);
				if (fQueue.empty())
					break;
				address = fQueue.front();
				fQueue.pop_front();
			}
			Bond bond;
			if (!fStore->Find(address, &bond))
				continue;
			int fd = DialL2cap(address, kPsmAudio);
			if (fd < 0) {
				_Note("Could not reach " + Shown(bond)
					+ ". Switch it on, then choose Connect.");
				continue;
			}
			if (_Pass(address, fd, true))
				_Note(Shown(bond) + " is connected.");
			else
				_Note("Sound over Bluetooth is not running. Sign out and in, "
					"then choose Connect.");
			close(fd);
		}
	}
}
