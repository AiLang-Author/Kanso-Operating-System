// Presents one playback stream. PipeWire when the system ships it, exclusive
// ALSA otherwise. The two backends do not run at the same time. The choice
// does not depend on whether the socket is up at this moment: PipeWire starts
// and restarts during boot, and an exclusive ALSA open in that gap would keep
// it down for the whole session.
#include <KansoSessionPaths.h>
#include "DeviceTimeSource.h"
#include "Engine.h"

#include <Application.h>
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
	FILE* file = fopen(kanso_session::AudioFile("sink").c_str(), "r");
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
	mkdir(kanso_session::AudioDir().c_str(), 0700);
	FILE* file = fopen(kanso_session::AudioFile("ready").c_str(), "w");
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
		fClock(NULL)
	{
	}

	void ReadyToRun() override
	{
		kanso_session::EnsureRuntimeEnv();

		fClock = new kanso::media::DeviceTimeSource();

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
		status_t status = kanso::media::engine_start(backend, fClock, device);
		if (status != B_OK) {
			fprintf(stderr, "media_presenter: %s engine: %s\n",
				wantPipeWire ? "PipeWire" : "ALSA", strerror(status));
		}
		write_ready(wantPipeWire ? "pipewire" : "alsa");
	}

private:
	kanso::media::DeviceTimeSource*	fClock;
};

}  // namespace


int
main()
{
	PresenterApp app;
	app.Run();
	return 0;
}
