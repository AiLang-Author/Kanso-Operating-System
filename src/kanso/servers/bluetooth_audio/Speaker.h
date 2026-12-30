#ifndef KANSO_SPEAKER_H
#define KANSO_SPEAKER_H

#include "Avdtp.h"
#include "pipewire/transport.h"

#include <pipewire/pipewire.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

// Runs a function on the main loop, where PipeWire's objects live.
typedef std::function<void(std::function<void()>)> MainCaller;

// One Bluetooth speaker or headset. A thread of its own talks to the device;
// everything else happens on the main loop. While the device is ready to
// play, PipeWire has a sound output for it.
class Speaker {
public:
	// The channel is the device's first; dialled tells who opened it. ended
	// is called on the main loop when the device is gone.
								Speaker(const std::string& address,
									const std::string& name, int channel,
									bool dialled, const MainCaller& main,
									const std::function<void(Speaker*)>& ended);
								~Speaker();

			// The channel for the sound, when the device opened it.
			// False when none is expected.
			bool				TakeSound(int channel);

			// PipeWire came up, or is about to go away.
			void				Attach(struct pw_context* context,
									struct pw_core* core);
			void				Detach();

			// 0 to 100, as the volume control shows it.
			void				SetVolume(int percent);

			bool				IsReady() const { return fHandle != NULL; }
			const std::string&	Address() const { return fAddress; }
			const std::string&	Name() const { return fName; }
			std::string			NodeName() const;

private:
			// On the device's thread.
			void				_Run();
			bool				_Connect();
			bool				_Wait(int milliseconds);
			// Dropped when this speaker is gone by then.
			void				_OnMain(const std::function<void()>& what);
			void				_Report(enum spa_bt_transport_state state);

	static	void				_Play(void* self, bool on);
			void				_Ready();
			void				_AddOutput();
			void				_ApplyVolume();

			std::string			fAddress;
			std::string			fName;
			MainCaller			fMain;
			std::function<void(Speaker*)> fEnded;

			int					fChannel;
			bool				fDialled;
			int					fWake;
			std::atomic<bool>	fQuit;
			std::atomic<bool>	fPlaying;
			std::atomic<int>	fSound;
			std::atomic<bool>	fWantsSound;
			Avdtp				fLink;
			std::shared_ptr<bool> fAlive;
			std::thread			fThread;

			struct pw_context*	fContext;
			struct pw_core*		fCore;
			struct spa_bt_device fDevice;
			struct spa_bt_transport fTransport;
			Avdtp::Bytes		fFormat;
			bool				fUsable;
			int					fVolume;
			struct spa_handle*	fHandle;
			struct pw_impl_node* fNode;
			struct pw_proxy*	fProxy;
};

#endif
