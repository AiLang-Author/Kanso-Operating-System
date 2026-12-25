// media_server. The roster and the add-on port share this process.
// The presenter owns the device, the mixer node, and the clock.
#include <KansoSessionPaths.h>
#include "MediaServerApp.h"

#include <Application.h>
#include <Message.h>
#include <OS.h>

#include <DataExchange.h>
#include <MediaDefs.h>
#include <MediaMisc.h>
#include <MediaSounds.h>
#include <ServerInterface.h>

#include "ServiceFd.h"
#include "port/Port.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>


namespace {

constexpr int32 kBeepPlay = 0x40;
constexpr int32 kBeepStop = 0x41;
constexpr int kMaxNodes = 64;

struct BeepCommand {
	char	path[256];
};

struct NodeRec {
	media_node_id	id;
	port_id			port;
	team_id			team;
	uint64			kinds;
	media_node_id	timesource;
	int32			refs;
	media_addon_id	addon;
	int32			flavor;
	char			name[B_MEDIA_NAME_LENGTH];
	bool			used;
};

pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
NodeRec gNodes[kMaxNodes];
media_node_id gNextId = 2;
media_node_id gMixer = 0;
media_node_id gOutput = 0;
media_node_id gInput = 0;
media_node_id gVideo = 0;
media_node_id gClock = 0;
int32 gNextBuffer = 1;
port_id gAddonPort = -1;

bool
system_node(uint64 kinds)
{
	return (kinds & (B_SYSTEM_MIXER | B_TIME_SOURCE | B_PHYSICAL_OUTPUT
		| B_PHYSICAL_INPUT)) != 0;
}

NodeRec*
find_id(media_node_id id)
{
	for (int i = 0; i < kMaxNodes; i++) {
		if (gNodes[i].used && gNodes[i].id == id)
			return &gNodes[i];
	}
	return NULL;
}

NodeRec*
find_port(port_id port)
{
	for (int i = 0; i < kMaxNodes; i++) {
		if (gNodes[i].used && gNodes[i].port == port)
			return &gNodes[i];
	}
	return NULL;
}

void
forget_role(media_node_id id)
{
	if (gMixer == id)
		gMixer = 0;
	if (gOutput == id)
		gOutput = 0;
	if (gInput == id)
		gInput = 0;
	if (gVideo == id)
		gVideo = 0;
	if (gClock == id)
		gClock = 0;
}

media_node
make_node(const NodeRec* rec)
{
	media_node node;
	node.node = rec->id;
	node.port = rec->port;
	node.kind = (uint32)rec->kinds;
	node.SetTeam(rec->team);
	return node;
}

void
reply_status(request_data* request, status_t result)
{
	reply_data reply;
	memset(&reply, 0, sizeof(reply));
	request->SendReply(result, &reply, sizeof(reply));
}

void
ensure_dir(const char* path)
{
	mkdir("/var/kanso", 0755);
	mkdir(path, 0755);
}

void
forward_beep(const char* path)
{
	if (path == NULL || path[0] == '\0')
		return;
	int fd = kanso::media::service_connect_system("media_beep");
	if (fd < 0)
		return;
	size_t n = strlen(path) + 1;
	ssize_t wrote = write(fd, path, n);
	(void)wrote;
	close(fd);
}

status_t
play_named(const char* event)
{
	const char* name = (event != NULL && event[0] != '\0')
		? event : MEDIA_SOUNDS_BEEP;
	char path[256];
	snprintf(path, sizeof(path), "tone:440");
	FILE* file = fopen(kanso_session::AudioFile("sounds").c_str(), "r");
	if (file != NULL) {
		char line[512];
		size_t len = strlen(name);
		while (fgets(line, sizeof(line), file) != NULL) {
			if (strncmp(line, name, len) == 0 && line[len] == '=') {
				char* value = line + len + 1;
				value[strcspn(value, "\r\n")] = '\0';
				if (value[0] != '\0')
					snprintf(path, sizeof(path), "%s", value);
				break;
			}
		}
		fclose(file);
	}
	forward_beep(path);
	return B_OK;
}

void
register_node(const server_register_node_request* request,
	server_register_node_reply* reply)
{
	memset(reply, 0, sizeof(*reply));
	NodeRec* slot = NULL;
	for (int i = 0; i < kMaxNodes; i++) {
		if (!gNodes[i].used) {
			slot = &gNodes[i];
			break;
		}
	}
	if (slot == NULL) {
		reply->result = B_NO_MEMORY;
		return;
	}
	memset(slot, 0, sizeof(*slot));
	slot->used = true;
	slot->id = gNextId++;
	if (gNextId < 2)
		gNextId = 2;
	slot->port = request->port;
	slot->team = request->team;
	slot->kinds = request->kinds;
	slot->timesource = request->timesource_id;
	slot->refs = 1;
	slot->addon = request->add_on_id;
	slot->flavor = request->flavor_id;
	snprintf(slot->name, sizeof(slot->name), "%s", request->name);
	if ((slot->kinds & B_SYSTEM_MIXER) != 0)
		gMixer = slot->id;
	if ((slot->kinds & B_PHYSICAL_OUTPUT) != 0 && gOutput == 0)
		gOutput = slot->id;
	if ((slot->kinds & B_SYSTEM_MIXER) != 0)
		gOutput = slot->id;
	// A physical input that produces raw video is the video input.
	// Every other physical input stays the audio input. GetVideoInput
	// reads gVideo. The node name is not part of the choice.
	if ((slot->kinds & B_PHYSICAL_INPUT) != 0
		&& request->output_format.type == B_MEDIA_RAW_VIDEO)
		gVideo = slot->id;
	else if ((slot->kinds & B_PHYSICAL_INPUT) != 0)
		gInput = slot->id;
	if ((slot->kinds & B_TIME_SOURCE) != 0)
		gClock = slot->id;
	reply->node_id = slot->id;
	reply->result = B_OK;
}

void
handle_server(int32 code, void* buffer, ssize_t size)
{
	if (code == kBeepPlay || code == kBeepStop) {
		BeepCommand command;
		memset(&command, 0, sizeof(command));
		if (size > 0) {
			size_t n = (size_t)size < sizeof(command) ? (size_t)size
				: sizeof(command) - 1;
			memcpy(&command, buffer, n);
		}
		if (code == kBeepStop || strcmp(command.path, "stop") == 0)
			forward_beep("stop");
		else
			forward_beep(command.path);
		return;
	}

	if (size < (ssize_t)sizeof(port_id))
		return;
	request_data* request = reinterpret_cast<request_data*>(buffer);

	switch (code) {
		case SERVER_REGISTER_APP:
		case SERVER_UNREGISTER_APP:
		case SERVER_SET_NODE:
		case SERVER_SET_NODE_CREATOR:
		case SERVER_CHANGE_FLAVOR_INSTANCES_COUNT:
		case SERVER_PUBLISH_INPUTS:
		case SERVER_PUBLISH_OUTPUTS:
		case SERVER_SET_NODE_TIMESOURCE:
			reply_status(request, B_OK);
			return;

		case SERVER_REGISTER_NODE: {
			if (size < (ssize_t)sizeof(server_register_node_request)) {
				reply_status(request, B_BAD_VALUE);
				return;
			}
			server_register_node_reply reply;
			pthread_mutex_lock(&gLock);
			register_node(
				reinterpret_cast<server_register_node_request*>(buffer),
				&reply);
			pthread_mutex_unlock(&gLock);
			request->SendReply(reply.result, &reply, sizeof(reply));
			return;
		}

		case SERVER_UNREGISTER_NODE: {
			server_unregister_node_reply reply;
			memset(&reply, 0, sizeof(reply));
			reply.add_on_id = -1;
			if (size >= (ssize_t)sizeof(server_unregister_node_request)) {
				media_node_id id = reinterpret_cast<
					server_unregister_node_request*>(buffer)->node_id;
				pthread_mutex_lock(&gLock);
				NodeRec* rec = find_id(id);
				if (rec != NULL) {
					reply.add_on_id = rec->addon;
					reply.flavor_id = rec->flavor;
					forget_role(id);
					rec->used = false;
				}
				pthread_mutex_unlock(&gLock);
			}
			request->SendReply(B_OK, &reply, sizeof(reply));
			return;
		}

		case SERVER_GET_NODE: {
			server_get_node_reply reply;
			memset(&reply, 0, sizeof(reply));
			reply.input_id = -1;
			if (size < (ssize_t)sizeof(server_get_node_request)) {
				request->SendReply(B_BAD_VALUE, &reply, sizeof(reply));
				return;
			}
			node_type type = reinterpret_cast<server_get_node_request*>(
				buffer)->type;
			pthread_mutex_lock(&gLock);
			media_node_id id = 0;
			if (type == AUDIO_MIXER)
				id = gMixer;
			else if (type == AUDIO_OUTPUT || type == AUDIO_OUTPUT_EX)
				id = gOutput != 0 ? gOutput : gMixer;
			else if (type == AUDIO_INPUT)
				id = gInput;
			else if (type == VIDEO_INPUT)
				id = gVideo;
			else if (type == TIME_SOURCE || type == SYSTEM_TIME_SOURCE)
				id = gClock;
			NodeRec* rec = find_id(id);
			if (rec != NULL) {
				rec->refs++;
				reply.node = make_node(rec);
				reply.result = B_OK;
			} else
				reply.result = B_NAME_NOT_FOUND;
			pthread_mutex_unlock(&gLock);
			request->SendReply(reply.result, &reply, sizeof(reply));
			return;
		}

		case SERVER_GET_NODE_FOR: {
			server_get_node_for_reply reply;
			memset(&reply, 0, sizeof(reply));
			if (size < (ssize_t)sizeof(server_get_node_for_request)) {
				request->SendReply(B_BAD_VALUE, &reply, sizeof(reply));
				return;
			}
			media_node_id id = reinterpret_cast<server_get_node_for_request*>(
				buffer)->node_id;
			pthread_mutex_lock(&gLock);
			NodeRec* rec = find_id(id);
			if (rec != NULL) {
				rec->refs++;
				reply.clone = make_node(rec);
				reply.result = B_OK;
			} else
				reply.result = B_NAME_NOT_FOUND;
			pthread_mutex_unlock(&gLock);
			request->SendReply(reply.result, &reply, sizeof(reply));
			return;
		}

		case SERVER_RELEASE_NODE:
		case SERVER_RELEASE_NODE_ALL: {
			if (size >= (ssize_t)sizeof(server_release_node_request)) {
				media_node node = reinterpret_cast<
					server_release_node_request*>(buffer)->node;
				pthread_mutex_lock(&gLock);
				NodeRec* rec = find_id(node.node);
				if (rec != NULL && rec->refs > 1)
					rec->refs--;
				else if (rec != NULL && !system_node(rec->kinds) && rec->refs > 0)
					rec->refs--;
				pthread_mutex_unlock(&gLock);
			}
			reply_status(request, B_OK);
			return;
		}

		case SERVER_NODE_ID_FOR: {
			server_node_id_for_reply reply;
			memset(&reply, 0, sizeof(reply));
			reply.node_id = -1;
			reply.result = B_NAME_NOT_FOUND;
			if (size >= (ssize_t)sizeof(server_node_id_for_request)) {
				port_id port = reinterpret_cast<server_node_id_for_request*>(
					buffer)->port;
				pthread_mutex_lock(&gLock);
				NodeRec* rec = find_port(port);
				if (rec != NULL) {
					reply.node_id = rec->id;
					reply.result = B_OK;
				}
				pthread_mutex_unlock(&gLock);
			}
			request->SendReply(reply.result, &reply, sizeof(reply));
			return;
		}

		case SERVER_GET_LIVE_NODE_INFO: {
			server_get_live_node_info_reply reply;
			memset(&reply, 0, sizeof(reply));
			reply.result = B_NAME_NOT_FOUND;
			if (size >= (ssize_t)sizeof(server_get_live_node_info_request)) {
				media_node node = reinterpret_cast<
					server_get_live_node_info_request*>(buffer)->node;
				pthread_mutex_lock(&gLock);
				NodeRec* rec = find_id(node.node);
				if (rec != NULL) {
					reply.live_info.node = make_node(rec);
					snprintf(reply.live_info.name,
						sizeof(reply.live_info.name), "%s", rec->name);
					reply.result = B_OK;
				}
				pthread_mutex_unlock(&gLock);
			}
			request->SendReply(reply.result, &reply, sizeof(reply));
			return;
		}

		case SERVER_GET_LIVE_NODES: {
			server_get_live_nodes_reply reply;
			memset(&reply, 0, sizeof(reply));
			reply.area = -1;
			int32 maxCount = MAX_LIVE_INFO;
			if (size >= (ssize_t)sizeof(server_get_live_nodes_request)) {
				int32 asked = reinterpret_cast<
					server_get_live_nodes_request*>(buffer)->max_count;
				if (asked > 0 && asked < maxCount)
					maxCount = asked;
			}
			pthread_mutex_lock(&gLock);
			for (int i = 0; i < kMaxNodes && reply.count < maxCount; i++) {
				if (!gNodes[i].used)
					continue;
				reply.live_info[reply.count].node = make_node(&gNodes[i]);
				snprintf(reply.live_info[reply.count].name,
					sizeof(reply.live_info[reply.count].name), "%s",
					gNodes[i].name);
				reply.count++;
			}
			pthread_mutex_unlock(&gLock);
			request->SendReply(B_OK, &reply, sizeof(reply));
			return;
		}

		case SERVER_GET_INSTANCES_FOR: {
			struct ShortInstances {
				status_t	result;
				int32		count;
			} reply;
			memset(&reply, 0, sizeof(reply));
			request->SendReply(B_OK, reinterpret_cast<reply_data*>(&reply),
				sizeof(reply));
			return;
		}

		case SERVER_GET_SHARED_BUFFER_AREA: {
			server_get_shared_buffer_area_reply reply;
			memset(&reply, 0, sizeof(reply));
			reply.area = -1;
			reply.address = NULL;
			request->SendReply(B_OK, &reply, sizeof(reply));
			return;
		}

		case SERVER_REGISTER_BUFFER: {
			server_register_buffer_reply reply;
			memset(&reply, 0, sizeof(reply));
			if (size < (ssize_t)sizeof(server_register_buffer_request)) {
				request->SendReply(B_BAD_VALUE, &reply, sizeof(reply));
				return;
			}
			const server_register_buffer_request* in
				= reinterpret_cast<server_register_buffer_request*>(buffer);
			reply.info = in->info;
			if (reply.info.buffer <= 0) {
				pthread_mutex_lock(&gLock);
				reply.info.buffer = gNextBuffer++;
				if (gNextBuffer <= 0)
					gNextBuffer = 1;
				pthread_mutex_unlock(&gLock);
			}
			request->SendReply(B_OK, &reply, sizeof(reply));
			return;
		}

		case SERVER_UNREGISTER_BUFFER:
		case SERVER_RESCAN_DEFAULTS:
			return;

		case SERVER_GET_DORMANT_NODES: {
			server_get_dormant_nodes_reply reply;
			memset(&reply, 0, sizeof(reply));
			request->SendReply(B_OK, &reply, sizeof(reply));
			return;
		}

		case SERVER_GET_DORMANT_NODE_FOR:
		case SERVER_GET_DORMANT_FLAVOR_INFO:
		case SERVER_REGISTER_ADD_ON:
			reply_status(request, B_NOT_SUPPORTED);
			return;

		default:
			if (code > SERVER_MESSAGE_START && code < SERVER_MESSAGE_END)
				reply_status(request, B_NOT_SUPPORTED);
			return;
	}
}

void
handle_addon(int32 code, void* buffer, ssize_t size)
{
	if (size < (ssize_t)sizeof(port_id))
		return;
	request_data* request = reinterpret_cast<request_data*>(buffer);
	if (code == ADD_ON_SERVER_INSTANTIATE_DORMANT_NODE) {
		add_on_server_instantiate_dormant_node_reply reply;
		memset(&reply, 0, sizeof(reply));
		request->SendReply(B_NOT_SUPPORTED, &reply, sizeof(reply));
		return;
	}
	if (code == ADD_ON_SERVER_RESCAN_ADD_ON_FLAVORS
		|| code == ADD_ON_SERVER_RESCAN_FINISHED_NOTIFY)
		return;
	reply_status(request, B_NOT_SUPPORTED);
}

void*
port_loop(void* arg)
{
	port_id port = (port_id)(intptr_t)arg;
	char buffer[65536];
	while (true) {
		port_message_info info;
		status_t peeked = _get_port_message_info_etc(port, &info, sizeof(info),
			0, 0);
		if (peeked == B_INTERRUPTED)
			continue;
		if (peeked != B_OK)
			break;
		SetReplyTeam(info.sender_team);
		int32 code = 0;
		ssize_t size = kanso::ipc::ReadPortWithFds(port, &code, buffer,
			sizeof(buffer), 0, 0, NULL, 0, NULL);
		if (size < 0) {
			SetReplyTeam(-1);
			if (size == B_INTERRUPTED)
				continue;
			break;
		}
		if (port == gAddonPort)
			handle_addon(code, buffer, size);
		else
			handle_server(code, buffer, size);
		SetReplyTeam(-1);
	}
	return NULL;
}

class MediaServerApp : public BApplication {
public:
	MediaServerApp()
		:
		BApplication(B_MEDIA_SERVER_SIGNATURE),
		fPort(-1)
	{
		ensure_dir(kanso_session::AudioDir().c_str());
		fPort = create_port(256, "media_server");
		if (fPort < 0) {
			fprintf(stderr, "media_server: create_port failed\n");
			return;
		}
		status_t published = kanso_publish_port(fPort, "media_server");
		if (published != B_OK)
			fprintf(stderr, "media_server: publish media_server: %s\n",
				strerror(published));
		published = kanso_publish_port(fPort, MEDIA_SERVER_PORT_NAME);
		if (published != B_OK)
			fprintf(stderr, "media_server: publish %s: %s\n",
				MEDIA_SERVER_PORT_NAME, strerror(published));

		gAddonPort = create_port(64, "media_addon_server");
		if (gAddonPort >= 0) {
			published = kanso_publish_port(gAddonPort,
				MEDIA_ADDON_SERVER_PORT_NAME);
			if (published != B_OK)
				fprintf(stderr, "media_server: publish add-on port: %s\n",
					strerror(published));
		}

		pthread_t thread;
		pthread_create(&thread, NULL, port_loop, (void*)(intptr_t)fPort);
		pthread_detach(thread);
		if (gAddonPort >= 0) {
			pthread_create(&thread, NULL, port_loop,
				(void*)(intptr_t)gAddonPort);
			pthread_detach(thread);
		}
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what == MEDIA_ADD_ON_SERVER_PLAY_MEDIA) {
			const char* name = NULL;
			message->FindString(MEDIA_NAME_KEY, &name);
			status_t error = play_named(name);
			BMessage reply;
			reply.AddInt32("error", error);
			message->SendReply(&reply);
			return;
		}
		if (message->what == MEDIA_SERVER_ADD_SYSTEM_BEEP_EVENT) {
			BMessage reply;
			reply.AddInt32("error", (int32)B_OK);
			message->SendReply(&reply);
			return;
		}
		if (message->what == MEDIA_SERVER_REQUEST_NOTIFICATIONS
			|| message->what == MEDIA_SERVER_CANCEL_NOTIFICATIONS) {
			BMessage reply;
			reply.AddInt32("error", (int32)B_OK);
			message->SendReply(&reply);
			return;
		}
		BApplication::MessageReceived(message);
	}

private:
	port_id	fPort;
};

}  // namespace


int
media_server_main()
{
	MediaServerApp app;
	app.Run();
	return 0;
}
