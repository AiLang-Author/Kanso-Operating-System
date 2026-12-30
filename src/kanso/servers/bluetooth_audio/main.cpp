// Plays sound on Bluetooth speakers and headsets. bluetooth_server, which is
// root, passes each connection here; this program runs as the person at the
// PC and gives PipeWire an output for each device.

#include "Speaker.h"

#include <kanso/shared/KansoSessionPaths.h>

#include "AudioRoute.h"
#include "BluetoothAudio.h"
#include "ServiceFd.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <map>

#include <pipewire/impl.h>


namespace {

class Player {
public:
							Player();
							~Player();

			int				Run();

private:
	static	void			_Error(void* self, uint32_t id, int seq, int result,
								const char* message);
	static	void			_Quit(void* self, int signal);
	static	void			_Tick(void* self, uint64_t count);
	static	int				_Call(struct spa_loop* loop, bool async,
								uint32_t seq, const void* data, size_t size,
								void* user);

			void			_OnMain(const std::function<void()>& what);
			void			_Listen();
			void			_TakeChannel(const std::string& address,
								const std::string& name, bool dialled,
								int channel);
			void			_ConnectPipeWire();
			void			_LosePipeWire();
			// Tells kanso-audio-policy which outputs there are.
			void			_WriteList();
			void			_ReadVolumes();

			struct pw_main_loop* fLoop;
			struct pw_context* fContext;
			struct pw_core*	fCore;
			struct spa_hook	fCoreListener;
			struct spa_source* fTimer;
			bool			fLost;
			std::string		fList;
			std::map<std::string, std::unique_ptr<Speaker>> fSpeakers;
};


Player::Player()
	:
	fLoop(pw_main_loop_new(NULL)),
	fContext(NULL),
	fCore(NULL),
	fCoreListener(),
	fTimer(NULL),
	fLost(false),
	fList("-")
{
}


Player::~Player()
{
	fSpeakers.clear();
	_WriteList();
	if (fCore != NULL)
		pw_core_disconnect(fCore);
	if (fContext != NULL)
		pw_context_destroy(fContext);
	if (fLoop != NULL)
		pw_main_loop_destroy(fLoop);
}


int
Player::Run()
{
	if (fLoop == NULL)
		return 1;
	struct pw_loop* loop = pw_main_loop_get_loop(fLoop);
	fContext = pw_context_new(loop, NULL, 0);
	if (fContext == NULL) {
		fprintf(stderr, "bluetooth_audio: no PipeWire context (%s)\n",
			strerror(errno));
		return 1;
	}
	pw_loop_add_signal(loop, SIGINT, _Quit, this);
	pw_loop_add_signal(loop, SIGTERM, _Quit, this);
	fTimer = pw_loop_add_timer(loop, _Tick, this);
	struct timespec quarter = { 0, 250000000 };
	pw_loop_update_timer(loop, fTimer, &quarter, &quarter, false);
	_Tick(this, 0);
	std::thread(&Player::_Listen, this).detach();
	pw_main_loop_run(fLoop);
	return 0;
}


void
Player::_Quit(void* self, int)
{
	pw_main_loop_quit(((Player*)self)->fLoop);
}


int
Player::_Call(struct spa_loop*, bool, uint32_t, const void*, size_t,
	void* user)
{
	std::unique_ptr<std::function<void()>> what((std::function<void()>*)user);
	(*what)();
	return 0;
}


void
Player::_OnMain(const std::function<void()>& what)
{
	pw_loop_invoke(pw_main_loop_get_loop(fLoop), _Call, 0, NULL, 0, false,
		new std::function<void()>(what));
}


void
Player::_ConnectPipeWire()
{
	static const struct pw_core_events kEvents = [] {
		struct pw_core_events events = {};
		events.version = PW_VERSION_CORE_EVENTS;
		events.error = _Error;
		return events;
	}();
	fCore = pw_context_connect(fContext, NULL, 0);
	if (fCore == NULL)
		return;
	spa_zero(fCoreListener);
	pw_core_add_listener(fCore, &fCoreListener, &kEvents, this);
	for (auto& entry : fSpeakers)
		entry.second->Attach(fContext, fCore);
}


void
Player::_Error(void* self, uint32_t id, int, int result, const char* message)
{
	fprintf(stderr, "bluetooth_audio: PipeWire: %s (%s)\n", message,
		strerror(-result));
	// media_server starts PipeWire again when a sound card comes or goes.
	if (id == PW_ID_CORE && result == -EPIPE)
		((Player*)self)->fLost = true;
}


void
Player::_LosePipeWire()
{
	fLost = false;
	for (auto& entry : fSpeakers)
		entry.second->Detach();
	spa_hook_remove(&fCoreListener);
	pw_core_disconnect(fCore);
	fCore = NULL;
}


void
Player::_Tick(void* self, uint64_t)
{
	Player* player = (Player*)self;
	if (player->fLost)
		player->_LosePipeWire();
	if (player->fCore == NULL)
		player->_ConnectPipeWire();
	player->_WriteList();
	player->_ReadVolumes();
}


// The volume control keeps one level for each output in this file.
void
Player::_ReadVolumes()
{
	if (fSpeakers.empty())
		return;
	char text[16384];
	FILE* file = fopen(kanso_session::AudioFile("volumes").c_str(), "r");
	if (file == NULL)
		return;
	text[fread(text, 1, sizeof(text) - 1, file)] = '\0';
	fclose(file);
	kanso::media::RouteVolume volumes[kanso::media::kRouteMaxOutputs];
	int count = kanso::media::route_read_volumes(text, volumes,
		kanso::media::kRouteMaxOutputs);
	for (int i = 0; i < count; i++) {
		if (strncmp(volumes[i].id, "bluetooth:", 10) != 0)
			continue;
		auto found = fSpeakers.find(volumes[i].id + 10);
		if (found != fSpeakers.end())
			found->second->SetVolume(volumes[i].percent);
	}
}


void
Player::_WriteList()
{
	std::string list;
	for (auto& entry : fSpeakers) {
		Speaker& speaker = *entry.second;
		if (!speaker.IsReady())
			continue;
		std::string name = speaker.Name();
		for (char& c : name) {
			if ((unsigned char)c < ' ')
				c = ' ';
		}
		list += speaker.Address() + "\t" + speaker.NodeName() + "\t" + name
			+ "\n";
	}
	if (list == fList)
		return;
	std::string path = kanso_session::RuntimeFile(BT_AUDIO_LIST);
	std::string fresh = path + ".kanso-new";
	FILE* file = fopen(fresh.c_str(), "w");
	if (file == NULL)
		return;
	bool ok = fputs(list.c_str(), file) >= 0;
	if (fclose(file) == 0 && ok && rename(fresh.c_str(), path.c_str()) == 0)
		fList = list;
	else
		unlink(fresh.c_str());
}


void
Player::_TakeChannel(const std::string& address, const std::string& name,
	bool dialled, int channel)
{
	auto found = fSpeakers.find(address);
	if (found != fSpeakers.end()) {
		if (!dialled && found->second->TakeSound(channel))
			return;
		// The device starts over, or the person chose Connect again.
		if (dialled && found->second->IsReady()) {
			close(channel);
			return;
		}
		fSpeakers.erase(found);
	}
	std::unique_ptr<Speaker> speaker(new Speaker(address, name, channel,
		dialled, [this](std::function<void()> what) { _OnMain(what); },
		[this](Speaker* gone) {
			auto entry = fSpeakers.find(gone->Address());
			if (entry != fSpeakers.end() && entry->second.get() == gone)
				fSpeakers.erase(entry);
			_WriteList();
		}));
	if (fCore != NULL)
		speaker->Attach(fContext, fCore);
	fSpeakers[address] = std::move(speaker);
}


void
Player::_Listen()
{
	for (;;) {
		int server = kanso::media::service_connect_system(BT_AUDIO_SERVICE);
		while (server >= 0) {
			BluetoothAudioChannel message = {};
			int channel = -1;
			int got = kanso::media::service_recv_fds(server, &message,
				sizeof(message), &channel, 1);
			message.address[sizeof(message.address) - 1] = '\0';
			message.name[sizeof(message.name) - 1] = '\0';
			if (got <= 0 || message.address[0] == '\0')
				break;
			std::string address = message.address;
			std::string name = message.name;
			bool dialled = message.dialled != 0;
			_OnMain([this, address, name, dialled, channel] {
				_TakeChannel(address, name, dialled, channel);
			});
		}
		if (server >= 0)
			close(server);
		sleep(2);
	}
}

}


int
main(int argc, char** argv)
{
	signal(SIGPIPE, SIG_IGN);
	pw_init(&argc, &argv);
	int status;
	{
		Player player;
		status = player.Run();
	}
	pw_deinit();
	// The listener may still wait for the server.
	_exit(status);
}
