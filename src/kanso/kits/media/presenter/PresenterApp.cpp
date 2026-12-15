// Presents one playback stream. PipeWire when the system ships it, exclusive
// ALSA otherwise. The two backends do not run at the same time. The choice
// does not depend on whether the socket is up at this moment: PipeWire starts
// and restarts during boot, and an exclusive ALSA open in that gap would keep
// it down for the whole session.
#include "DeviceTimeSource.h"
#include "Engine.h"
#include "MixerNode.h"

#include <Application.h>
#include <MediaRoster.h>
#include <MediaMisc.h>
#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>


namespace {

const char* kSignature = "application/x-vnd.Kanso-media-presenter";


bool
pipewire_installed()
{
	return access("/usr/bin/pipewire", X_OK) == 0;
}


void
read_sink(char* device, size_t size)
{
	snprintf(device, size, "hw:0,0");
	FILE* file = fopen("/var/kanso/audio/sink", "r");
	if (file == NULL)
		return;
	if (fgets(device, (int)size, file) == NULL)
		snprintf(device, size, "hw:0,0");
	else
		device[strcspn(device, "\r\n")] = '\0';
	fclose(file);
	if (device[0] == '\0')
		snprintf(device, size, "hw:0,0");
}


void
write_ready(const char* backend)
{
	mkdir("/var/kanso", 0755);
	mkdir("/var/kanso/audio", 0755);
	FILE* file = fopen("/var/kanso/audio/ready", "w");
	if (file == NULL)
		return;
	fprintf(file, "%s\n", backend);
	fclose(file);
}


class PresenterApp : public BApplication {
public:
	PresenterApp()
		:
		BApplication(kSignature),
		fClock(NULL),
		fMixer(NULL)
	{
	}

	void ReadyToRun() override
	{
		if (getenv("XDG_RUNTIME_DIR") == NULL)
			setenv("XDG_RUNTIME_DIR", "/run/user/0", 0);

		for (int i = 0; i < 100; i++) {
			if (find_port(MEDIA_SERVER_PORT_NAME) >= 0)
				break;
			snooze(100000);
		}

		status_t status = B_OK;
		BMediaRoster* roster = BMediaRoster::Roster(&status);
		if (roster == NULL || status != B_OK) {
			fprintf(stderr, "media_presenter: roster: %s\n", strerror(status));
			Quit();
			return;
		}

		fClock = new kanso::media::DeviceTimeSource();
		fMixer = new kanso::media::MixerNode();
		status = roster->RegisterNode(fClock);
		if (status != B_OK) {
			fprintf(stderr, "media_presenter: clock: %s\n", strerror(status));
			Quit();
			return;
		}
		status = roster->RegisterNode(fMixer);
		if (status != B_OK) {
			fprintf(stderr, "media_presenter: mixer: %s\n", strerror(status));
			Quit();
			return;
		}
		roster->SetTimeSourceFor(fMixer->ID(), fClock->ID());
		roster->StartNode(fClock->Node(), 0);
		roster->StartNode(fMixer->Node(), 0);

		const char* forced = getenv("KANSO_AUDIO_BACKEND");
		bool wantPipeWire = pipewire_installed();
		if (forced != NULL && strcmp(forced, "alsa") == 0)
			wantPipeWire = false;
		else if (forced != NULL && strcmp(forced, "pipewire") == 0)
			wantPipeWire = true;

		char device[64];
		read_sink(device, sizeof(device));
		kanso::media::EngineBackend backend = wantPipeWire
			? kanso::media::kEnginePipeWire : kanso::media::kEngineAlsa;
		status = kanso::media::engine_start(backend, fClock, device);
		if (status != B_OK) {
			fprintf(stderr, "media_presenter: %s engine: %s\n",
				wantPipeWire ? "PipeWire" : "ALSA", strerror(status));
		}
		write_ready(wantPipeWire ? "pipewire" : "alsa");
	}

private:
	kanso::media::DeviceTimeSource*	fClock;
	kanso::media::MixerNode*		fMixer;
};

}  // namespace


int
main()
{
	PresenterApp app;
	app.Run();
	return 0;
}
