// BMidiRoster on the Linux sequencer. PipeWire is tried when its socket is
// up and KANSO_AUDIO_BACKEND does not force ALSA. This host has no PipeWire
// sequencer plugin, so the open falls through to the ALSA sequencer. Kernel
// MIDI drivers stay in Linux. There is no midi_server.

#include <KansoSessionPaths.h>
#include <MidiConsumer.h>
#include <MidiProducer.h>
#include <MidiRoster.h>

#include <Locker.h>
#include <Messenger.h>

#include <algorithm>
#include <atomic>
#include <errno.h>
#include <map>
#include <poll.h>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vector>

#include <alsa/asoundlib.h>

int32 _midi_event_thread(void*);

namespace BPrivate {

class BMidiRosterLooper {
public:
	static BMidiEndpoint* MakeRemote(const char* name, int client, int port,
		bool consumer);
	static void DropRemote(BMidiEndpoint* endp);
	static void ForgetConsumer(BMidiConsumer* cons);
	static BMidiLocalConsumer* FindLocalConsumer(int port);
	static void SubscribeProducer(BMidiProducer* prod);
};

}  // namespace BPrivate


namespace {

struct PortAddr {
	int		client;
	int		port;
	int		local;
};

BLocker&
roster_lock()
{
	static BLocker lock("MidiRoster");
	return lock;
}

snd_seq_t*			gSeq = NULL;
int					gClient = -1;
int					gAnnounce = -1;
const char*			gService = "alsa";
std::atomic<bool>	gQuit(false);
thread_id			gThread = -1;
BMessenger*			gWatcher = NULL;
std::vector<BMidiEndpoint*>		gEndpoints;
std::map<BMidiEndpoint*, PortAddr>	gPorts;
thread_local int32	gProducerId = 0;
int32				gNextLocalId = 1;
std::set<BMidiEndpoint*>	gReaping;


bool
endpoint_reaping(BMidiEndpoint* endp)
{
	return gReaping.find(endp) != gReaping.end();
}


bool
pipewire_socket_up()
{
	return access(kanso_session::RuntimeFile("pipewire-0").c_str(), F_OK) == 0;
}


void
quiet_alsa(const char*, int, const char*, int, const char*, ...)
{
}


bool midi_pass();


void
start_reader()
{
	if (gThread >= 0)
		return;
	gQuit.store(false);
	gThread = spawn_thread(_midi_event_thread, "midi roster",
		B_REAL_TIME_PRIORITY, NULL);
	if (gThread >= 0)
		resume_thread(gThread);
}


void
ensure_seq()
{
	if (gSeq != NULL)
		return;

	const char* forced = getenv("KANSO_AUDIO_BACKEND");
	bool wantPipeWire = pipewire_socket_up();
	if (forced != NULL && strcmp(forced, "alsa") == 0)
		wantPipeWire = false;
	else if (forced != NULL && strcmp(forced, "pipewire") == 0)
		wantPipeWire = true;

	bool opened = false;
	if (wantPipeWire) {
		// The name is absent on hosts where PipeWire only bridges the
		// kernel sequencer. Silence that one miss, then use "default".
		snd_lib_error_handler_t previous = snd_lib_error;
		snd_lib_error_set_handler(quiet_alsa);
		opened = snd_seq_open(&gSeq, "pipewire", SND_SEQ_OPEN_DUPLEX, 0) >= 0;
		snd_lib_error_set_handler(previous);
		if (opened)
			gService = "pipewire";
		else
			gSeq = NULL;
	}
	if (!opened) {
		if (snd_seq_open(&gSeq, "default", SND_SEQ_OPEN_DUPLEX, 0) < 0) {
			gSeq = NULL;
			return;
		}
		gService = "alsa";
	}

	snd_seq_set_client_name(gSeq, "Kanso");
	snd_seq_nonblock(gSeq, 1);
	gClient = snd_seq_client_id(gSeq);
	gAnnounce = snd_seq_create_simple_port(gSeq, "announce",
		SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_NO_EXPORT,
		SND_SEQ_PORT_TYPE_APPLICATION);
	if (gAnnounce >= 0) {
		snd_seq_connect_from(gSeq, gAnnounce, SND_SEQ_CLIENT_SYSTEM,
			SND_SEQ_PORT_SYSTEM_ANNOUNCE);
	}
	start_reader();
}


struct SeqStop {
	~SeqStop()
	{
		gQuit.store(true);
		if (gThread >= 0) {
			status_t result;
			wait_for_thread(gThread, &result);
			gThread = -1;
		}
		if (gSeq != NULL) {
			snd_seq_close(gSeq);
			gSeq = NULL;
		}
	}
};

SeqStop gStop;


PortAddr*
addr_of(BMidiEndpoint* endp)
{
	std::map<BMidiEndpoint*, PortAddr>::iterator it = gPorts.find(endp);
	if (it == gPorts.end())
		return NULL;
	return &it->second;
}


void
send_watch(BMessage* message, BMidiEndpoint* endp)
{
	if (gWatcher == NULL || message == NULL || endp == NULL)
		return;
	message->what = B_MIDI_EVENT;
	message->AddInt32("be:id", endp->ID());
	message->AddString("be:type", endp->IsConsumer() ? "consumer" : "producer");
	gWatcher->SendMessage(message);
}


void
watch_op(BMidiEndpoint* endp, int32 op)
{
	if (gWatcher == NULL || endp == NULL)
		return;
	BMessenger watcher = *gWatcher;
	int32 id = endp->ID();
	bool consumer = endp->IsConsumer();
	roster_lock().Unlock();
	BMessage message;
	message.what = B_MIDI_EVENT;
	message.AddInt32("be:op", op);
	message.AddInt32("be:id", id);
	message.AddString("be:type", consumer ? "consumer" : "producer");
	watcher.SendMessage(&message);
	roster_lock().Lock();
}


int32
remote_id(int client, int port, bool consumerHalf)
{
	int32 id = ((client + 1) << 16) | (port + 1);
	if (consumerHalf)
		id |= 0x40000000;
	return id;
}


BMidiEndpoint*
find_id(int32 id)
{
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		if (gEndpoints[i]->ID() == id)
			return gEndpoints[i];
	}
	return NULL;
}


BMidiEndpoint*
find_remote(int client, int port, bool consumer)
{
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		BMidiEndpoint* endp = gEndpoints[i];
		if (endp->IsLocal() || endp->IsConsumer() != consumer)
			continue;
		PortAddr* addr = addr_of(endp);
		if (addr != NULL && addr->client == client && addr->port == port)
			return endp;
	}
	return NULL;
}





void
rescan()
{
	ensure_seq();
	if (gSeq == NULL)
		return;

	struct Seen {
		int client;
		int port;
		bool read;
		bool write;
		char name[128];
	};
	std::vector<Seen> seen;
	snd_seq_client_info_t* cinfo;
	snd_seq_port_info_t* pinfo;
	snd_seq_client_info_alloca(&cinfo);
	snd_seq_port_info_alloca(&pinfo);
	snd_seq_client_info_set_client(cinfo, -1);
	while (snd_seq_query_next_client(gSeq, cinfo) >= 0) {
		int client = snd_seq_client_info_get_client(cinfo);
		if (client == SND_SEQ_CLIENT_SYSTEM || client == gClient)
			continue;
		snd_seq_port_info_set_client(pinfo, client);
		snd_seq_port_info_set_port(pinfo, -1);
		while (snd_seq_query_next_port(gSeq, pinfo) >= 0) {
			unsigned caps = snd_seq_port_info_get_capability(pinfo);
			bool read = (caps & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) != 0;
			bool write = (caps & (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)) != 0;
			if (!read && !write)
				continue;
			Seen row;
			row.client = client;
			row.port = snd_seq_port_info_get_port(pinfo);
			row.read = read;
			row.write = write;
			const char* name = snd_seq_port_info_get_name(pinfo);
			snprintf(row.name, sizeof(row.name), "%s",
				name != NULL ? name : "MIDI");
			seen.push_back(row);
		}
	}

	std::vector<BMidiEndpoint*> stale;
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		BMidiEndpoint* endp = gEndpoints[i];
		if (endp->IsLocal())
			continue;
		PortAddr* addr = addr_of(endp);
		bool keep = false;
		if (addr != NULL) {
			for (size_t s = 0; s < seen.size(); s++) {
				if (seen[s].client != addr->client || seen[s].port != addr->port)
					continue;
				if (endp->IsConsumer() ? seen[s].write : seen[s].read) {
					keep = true;
					break;
				}
			}
		}
		if (!keep)
			stale.push_back(endp);
	}
	for (size_t i = 0; i < stale.size(); i++)
		BPrivate::BMidiRosterLooper::DropRemote(stale[i]);

	for (size_t s = 0; s < seen.size(); s++) {
		if (seen[s].read && find_remote(seen[s].client, seen[s].port, false) == NULL) {
			BMidiEndpoint* endp = BPrivate::BMidiRosterLooper::MakeRemote(
				seen[s].name, seen[s].client, seen[s].port, false);
			watch_op(endp, B_MIDI_REGISTERED);
		}
		if (seen[s].write && find_remote(seen[s].client, seen[s].port, true) == NULL) {
			BMidiEndpoint* endp = BPrivate::BMidiRosterLooper::MakeRemote(
				seen[s].name, seen[s].client, seen[s].port, true);
			watch_op(endp, B_MIDI_REGISTERED);
		}
	}
}


bool
local_address(BMidiEndpoint* endp, snd_seq_addr_t* out)
{
	PortAddr* addr = addr_of(endp);
	if (addr == NULL)
		return false;
	if (endp->IsLocal()) {
		if (addr->local < 0 || gClient < 0)
			return false;
		out->client = (unsigned char)gClient;
		out->port = (unsigned char)addr->local;
		return true;
	}
	out->client = (unsigned char)addr->client;
	out->port = (unsigned char)addr->port;
	return true;
}


status_t
alsa_subscribe(BMidiProducer* prod, BMidiConsumer* cons, bool connect)
{
	if (prod->IsLocal() && cons->IsLocal())
		return B_OK;
	ensure_seq();
	if (gSeq == NULL)
		return B_DEVICE_NOT_FOUND;

	snd_seq_addr_t sender;
	snd_seq_addr_t dest;
	if (!local_address(prod, &sender) || !local_address(cons, &dest))
		return B_ERROR;

	snd_seq_port_subscribe_t* sub;
	snd_seq_port_subscribe_alloca(&sub);
	snd_seq_port_subscribe_set_sender(sub, &sender);
	snd_seq_port_subscribe_set_dest(sub, &dest);
	int err = connect ? snd_seq_subscribe_port(gSeq, sub)
		: snd_seq_unsubscribe_port(gSeq, sub);
	if (err == -EEXIST || err == -ENOENT)
		return B_OK;
	if (err < 0)
		return err;
	return B_OK;
}


void
alsa_send(BMidiLocalProducer* prod, const uint8* data, size_t length)
{
	if (!roster_lock().Lock())
		return;
	ensure_seq();
	PortAddr* addr = addr_of(prod);
	if (gSeq == NULL || addr == NULL || addr->local < 0 || length == 0) {
		roster_lock().Unlock();
		return;
	}
	int local = addr->local;
	snd_midi_event_t* coder = NULL;
	if (snd_midi_event_new(length + 8, &coder) < 0) {
		roster_lock().Unlock();
		return;
	}
	snd_midi_event_reset_encode(coder);
	snd_midi_event_no_status(coder, 1);
	snd_seq_event_t ev;
	snd_seq_ev_clear(&ev);
	long used = snd_midi_event_encode(coder, data, length, &ev);
	if (used <= 0 || ev.type == SND_SEQ_EVENT_NONE) {
		if (length == 6 && data[0] == 0xff && data[1] == 0x51 && data[2] == 0x03) {
			int32 us = (data[3] << 16) | (data[4] << 8) | data[5];
			snd_seq_ev_clear(&ev);
			snd_seq_ev_set_fixed(&ev);
			ev.type = SND_SEQ_EVENT_TEMPO;
			ev.data.queue.param.value = us > 0 ? us : 500000;
		} else {
			snd_midi_event_free(coder);
			roster_lock().Unlock();
			return;
		}
	}
	snd_seq_ev_set_source(&ev, local);
	snd_seq_ev_set_subs(&ev);
	snd_seq_ev_set_direct(&ev);
	snd_seq_event_output(gSeq, &ev);
	snd_seq_drain_output(gSeq);
	snd_midi_event_free(coder);
	roster_lock().Unlock();
}


void
bytes_from_event(const snd_seq_event_t* ev, uint8* data, size_t capacity,
	size_t* length)
{
	*length = 0;
	if (data == NULL || capacity == 0)
		return;
	switch (ev->type) {
		case SND_SEQ_EVENT_NOTEON:
			data[0] = B_NOTE_ON | (ev->data.note.channel & 0x0f);
			data[1] = ev->data.note.note;
			data[2] = ev->data.note.velocity;
			*length = 3;
			break;
		case SND_SEQ_EVENT_NOTEOFF:
			data[0] = B_NOTE_OFF | (ev->data.note.channel & 0x0f);
			data[1] = ev->data.note.note;
			data[2] = ev->data.note.velocity;
			*length = 3;
			break;
		case SND_SEQ_EVENT_KEYPRESS:
			data[0] = B_KEY_PRESSURE | (ev->data.note.channel & 0x0f);
			data[1] = ev->data.note.note;
			data[2] = ev->data.note.velocity;
			*length = 3;
			break;
		case SND_SEQ_EVENT_CONTROLLER:
			data[0] = B_CONTROL_CHANGE | (ev->data.control.channel & 0x0f);
			data[1] = ev->data.control.param;
			data[2] = ev->data.control.value;
			*length = 3;
			break;
		case SND_SEQ_EVENT_PGMCHANGE:
			data[0] = B_PROGRAM_CHANGE | (ev->data.control.channel & 0x0f);
			data[1] = ev->data.control.value;
			*length = 2;
			break;
		case SND_SEQ_EVENT_CHANPRESS:
			data[0] = B_CHANNEL_PRESSURE | (ev->data.control.channel & 0x0f);
			data[1] = ev->data.control.value;
			*length = 2;
			break;
		case SND_SEQ_EVENT_PITCHBEND: {
			int value = ev->data.control.value + 8192;
			if (value < 0)
				value = 0;
			if (value > 16383)
				value = 16383;
			data[0] = B_PITCH_BEND | (ev->data.control.channel & 0x0f);
			data[1] = value & 0x7f;
			data[2] = (value >> 7) & 0x7f;
			*length = 3;
			break;
		}
		case SND_SEQ_EVENT_CLOCK:
			data[0] = B_TIMING_CLOCK;
			*length = 1;
			break;
		case SND_SEQ_EVENT_START:
			data[0] = B_START;
			*length = 1;
			break;
		case SND_SEQ_EVENT_CONTINUE:
			data[0] = B_CONTINUE;
			*length = 1;
			break;
		case SND_SEQ_EVENT_STOP:
			data[0] = B_STOP;
			*length = 1;
			break;
		case SND_SEQ_EVENT_SONGPOS:
			data[0] = B_SONG_POSITION;
			data[1] = ev->data.control.value & 0x7f;
			data[2] = (ev->data.control.value >> 7) & 0x7f;
			*length = 3;
			break;
		case SND_SEQ_EVENT_SONGSEL:
			data[0] = B_SONG_SELECT;
			data[1] = ev->data.control.value & 0x7f;
			*length = 2;
			break;
		case SND_SEQ_EVENT_QFRAME:
			data[0] = B_MIDI_TIME_CODE;
			data[1] = ev->data.control.value & 0x7f;
			*length = 2;
			break;
		case SND_SEQ_EVENT_TUNE_REQUEST:
			data[0] = B_TUNE_REQUEST;
			*length = 1;
			break;
		case SND_SEQ_EVENT_RESET:
			data[0] = B_SYSTEM_RESET;
			*length = 1;
			break;
		case SND_SEQ_EVENT_SENSING:
			data[0] = B_ACTIVE_SENSING;
			*length = 1;
			break;
		case SND_SEQ_EVENT_TEMPO: {
			int32 us = ev->data.queue.param.value;
			if (us <= 0)
				us = 500000;
			data[0] = 0xff;
			data[1] = 0x51;
			data[2] = 0x03;
			data[3] = (us >> 16) & 0xff;
			data[4] = (us >> 8) & 0xff;
			data[5] = us & 0xff;
			*length = 6;
			break;
		}
		case SND_SEQ_EVENT_SYSEX:
			if (ev->data.ext.ptr != NULL && ev->data.ext.len > 0
				&& (size_t)ev->data.ext.len <= capacity) {
				memcpy(data, ev->data.ext.ptr, ev->data.ext.len);
				*length = ev->data.ext.len;
			}
			break;
		default:
			break;
	}
}





int32
producer_id_for(int client, int port)
{
	BMidiEndpoint* endp = find_remote(client, port, false);
	if (endp == NULL)
		return 0;
	return endp->ID();
}


void
deliver(BMidiLocalConsumer* cons, int32 producer, uint8* data, size_t length)
{
	if (cons == NULL || data == NULL || length == 0)
		return;
	cons->Acquire();
	gProducerId = producer;
	cons->Data(data, length, true, system_time());
	cons->Release();
}


bool
midi_pass()
{
	if (gQuit.load())
		return false;
	if (!roster_lock().Lock()) {
		snooze(100000);
		return !gQuit.load();
	}
	if (gSeq == NULL) {
		roster_lock().Unlock();
		snooze(100000);
		return !gQuit.load();
	}
	int count = snd_seq_poll_descriptors_count(gSeq, POLLIN);
	struct pollfd pfds[8];
	if (count > 8)
		count = 8;
	if (count > 0)
		snd_seq_poll_descriptors(gSeq, pfds, (unsigned)count, POLLIN);
	roster_lock().Unlock();

	if (count <= 0) {
		snooze(100000);
		return !gQuit.load();
	}
	poll(pfds, (nfds_t)count, 100);
	if (gQuit.load())
		return false;

	if (!roster_lock().Lock())
		return !gQuit.load();
	bool refresh = false;
	struct Pending {
		BMidiLocalConsumer* cons;
		int32 producer;
		uint8 data[512];
		size_t length;
	};
	std::vector<Pending> pending;
	if (gSeq != NULL) {
		snd_seq_event_t* ev = NULL;
		int err;
		while ((err = snd_seq_event_input(gSeq, &ev)) >= 0 && ev != NULL) {
			if (ev->type == SND_SEQ_EVENT_PORT_START
				|| ev->type == SND_SEQ_EVENT_PORT_EXIT
				|| ev->type == SND_SEQ_EVENT_PORT_CHANGE
				|| ev->type == SND_SEQ_EVENT_CLIENT_START
				|| ev->type == SND_SEQ_EVENT_CLIENT_EXIT) {
				refresh = true;
				continue;
			}
			if (ev->dest.client != gClient || ev->dest.port == gAnnounce)
				continue;
			if (ev->source.client == gClient)
				continue;
			BMidiLocalConsumer* cons =
				BPrivate::BMidiRosterLooper::FindLocalConsumer(ev->dest.port);
			if (cons == NULL)
				continue;
			Pending row;
			row.cons = cons;
			row.producer = producer_id_for(ev->source.client, ev->source.port);
			bytes_from_event(ev, row.data, sizeof(row.data), &row.length);
			if (row.length > 0 && row.length <= sizeof(row.data)) {
				cons->Acquire();
				pending.push_back(row);
			}
		}
		if (refresh)
			rescan();
	}
	roster_lock().Unlock();

	for (size_t i = 0; i < pending.size(); i++) {
		deliver(pending[i].cons, pending[i].producer, pending[i].data,
			pending[i].length);
		pending[i].cons->Release();
	}
	return !gQuit.load();
}

}  // namespace


namespace BPrivate {

BMidiEndpoint*
BMidiRosterLooper::MakeRemote(const char* name, int client, int port,
	bool consumer)
{
	BMidiEndpoint* endp;
	if (consumer)
		endp = new BMidiConsumer(name);
	else
		endp = new BMidiProducer(name);
	endp->fIsLocal = false;
	endp->fIsRegistered = true;
	endp->fIsAlive = true;
	endp->fId = remote_id(client, port, false);
	if (find_id(endp->fId) != NULL)
		endp->fId = remote_id(client, port, true);
	PortAddr addr;
	addr.client = client;
	addr.port = port;
	addr.local = -1;
	gPorts[endp] = addr;
	gEndpoints.push_back(endp);
	return endp;
}


void
BMidiRosterLooper::DropRemote(BMidiEndpoint* endp)
{
	if (endp == NULL)
		return;
	endp->fIsAlive = false;
	endp->fIsRegistered = false;
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		if (gEndpoints[i] == endp) {
			gEndpoints.erase(gEndpoints.begin() + i);
			break;
		}
	}
	gPorts.erase(endp);
	gReaping.insert(endp);
	watch_op(endp, B_MIDI_UNREGISTERED);
	gReaping.erase(endp);
	if (endp->fRefCount <= 0)
		delete endp;
}


BMidiLocalConsumer*
BMidiRosterLooper::FindLocalConsumer(int port)
{
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		BMidiEndpoint* endp = gEndpoints[i];
		if (!endp->IsLocal() || !endp->IsConsumer() || !endp->IsRegistered())
			continue;
		PortAddr* addr = addr_of(endp);
		if (addr != NULL && addr->local == port)
			return static_cast<BMidiLocalConsumer*>(endp);
	}
	return NULL;
}


void
BMidiRosterLooper::SubscribeProducer(BMidiProducer* prod)
{
	if (prod == NULL)
		return;
	std::vector<BMidiConsumer*> consumers;
	if (prod->LockProducer()) {
		for (int32 i = 0; i < prod->CountConsumers(); i++)
			consumers.push_back(prod->ConsumerAt(i));
		prod->UnlockProducer();
	}
	for (size_t i = 0; i < consumers.size(); i++)
		alsa_subscribe(prod, consumers[i], true);
}


void
BMidiRosterLooper::ForgetConsumer(BMidiConsumer* cons)
{
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		BMidiEndpoint* endp = gEndpoints[i];
		if (!endp->IsProducer())
			continue;
		BMidiProducer* prod = static_cast<BMidiProducer*>(endp);
		if (prod->LockProducer()) {
			prod->fConnections->RemoveItem(cons);
			prod->UnlockProducer();
		}
	}
}

}  // namespace BPrivate


int32
_midi_event_thread(void*)
{
	while (midi_pass()) {
		if (!roster_lock().Lock())
			continue;
		bigtime_t now = system_time();
		std::vector<BMidiLocalConsumer*> timed;
		for (size_t i = 0; i < gEndpoints.size(); i++) {
			BMidiEndpoint* endp = gEndpoints[i];
			if (!endp->IsLocal() || !endp->IsConsumer())
				continue;
			BMidiLocalConsumer* cons = static_cast<BMidiLocalConsumer*>(endp);
			if (cons->fTimeout >= 0 && now >= cons->fTimeout) {
				cons->Acquire();
				timed.push_back(cons);
			}
		}
		for (size_t i = 0; i < timed.size(); i++) {
			void* data = timed[i]->fTimeoutData;
			timed[i]->fTimeout = -1;
			timed[i]->fTimeoutData = NULL;
			roster_lock().Unlock();
			timed[i]->Timeout(data);
			timed[i]->Release();
			if (!roster_lock().Lock())
				return 0;
		}
		roster_lock().Unlock();
	}
	return 0;
}


const char*
BMidiEndpoint::Name() const
{
	const char* name = NULL;
	if (roster_lock().Lock()) {
		name = fName.String();
		roster_lock().Unlock();
	}
	return name;
}


void
BMidiEndpoint::SetName(const char* name)
{
	if (name == NULL || IsRemote() || !IsValid())
		return;
	if (!roster_lock().Lock())
		return;
	if (fName != name) {
		fName.SetTo(name);
		PortAddr* addr = addr_of(this);
		if (gSeq != NULL && addr != NULL && addr->local >= 0) {
			snd_seq_port_info_t* info;
			snd_seq_port_info_alloca(&info);
			if (snd_seq_get_port_info(gSeq, addr->local, info) >= 0) {
				snd_seq_port_info_set_name(info, name);
				snd_seq_set_port_info(gSeq, addr->local, info);
			}
		}
		watch_op(this, B_MIDI_CHANGED_NAME);
	}
	roster_lock().Unlock();
}


int32
BMidiEndpoint::ID() const
{
	return fId;
}


bool
BMidiEndpoint::IsProducer() const
{
	return !fIsConsumer;
}


bool
BMidiEndpoint::IsConsumer() const
{
	return fIsConsumer;
}


bool
BMidiEndpoint::IsRemote() const
{
	return !fIsLocal;
}


bool
BMidiEndpoint::IsLocal() const
{
	return fIsLocal;
}


bool
BMidiEndpoint::IsPersistent() const
{
	return false;
}


bool
BMidiEndpoint::IsValid() const
{
	if (!roster_lock().Lock())
		return false;
	bool valid = fIsLocal ? fId > 0 : fIsRegistered;
	roster_lock().Unlock();
	return valid;
}


status_t
BMidiEndpoint::Release()
{
	if (!roster_lock().Lock())
		return B_ERROR;
	int32 old = atomic_add(&fRefCount, -1);
	bool die = old == 1 && (IsLocal() || !fIsAlive) && !endpoint_reaping(this);
	if (die) {
		// Nobody may find it and acquire it again before it is deleted.
		gEndpoints.erase(std::remove(gEndpoints.begin(), gEndpoints.end(),
			this), gEndpoints.end());
	}
	roster_lock().Unlock();
	if (die)
		delete this;
	return B_OK;
}


status_t
BMidiEndpoint::Acquire()
{
	atomic_add(&fRefCount, 1);
	return B_OK;
}


status_t
BMidiEndpoint::SetProperties(const BMessage* properties)
{
	if (properties == NULL)
		return B_BAD_VALUE;
	if (IsRemote() || !IsValid())
		return B_ERROR;
	if (!roster_lock().Lock())
		return B_ERROR;
	*fProperties = *properties;
	watch_op(this, B_MIDI_CHANGED_PROPERTIES);
	roster_lock().Unlock();
	return B_OK;
}


status_t
BMidiEndpoint::GetProperties(BMessage* properties) const
{
	if (properties == NULL)
		return B_BAD_VALUE;
	if (!roster_lock().Lock())
		return B_ERROR;
	*properties = *fProperties;
	roster_lock().Unlock();
	return B_OK;
}


status_t
BMidiEndpoint::Register()
{
	if (IsRemote())
		return B_ERROR;
	if (IsRegistered())
		return B_OK;
	if (!IsValid())
		return B_ERROR;
	return SendRegisterRequest(true);
}


status_t
BMidiEndpoint::Unregister()
{
	if (IsRemote())
		return B_ERROR;
	if (!IsRegistered())
		return B_OK;
	if (!IsValid())
		return B_ERROR;
	return SendRegisterRequest(false);
}


BMidiEndpoint::BMidiEndpoint(const char* name)
{
	if (name != NULL)
		fName.SetTo(name);
	fId = 0;
	fRefCount = 0;
	fIsLocal = false;
	fIsRegistered = false;
	fIsAlive = true;
	fIsConsumer = false;
	fProperties = new BMessage();
}


BMidiEndpoint::~BMidiEndpoint()
{
	delete fProperties;
}


void BMidiEndpoint::_Reserved1() {}
void BMidiEndpoint::_Reserved2() {}
void BMidiEndpoint::_Reserved3() {}
void BMidiEndpoint::_Reserved4() {}
void BMidiEndpoint::_Reserved5() {}
void BMidiEndpoint::_Reserved6() {}
void BMidiEndpoint::_Reserved7() {}
void BMidiEndpoint::_Reserved8() {}


bool
BMidiEndpoint::IsRegistered() const
{
	return fIsRegistered;
}


bool
BMidiEndpoint::LockLooper() const
{
	return roster_lock().Lock();
}


void
BMidiEndpoint::UnlockLooper() const
{
	roster_lock().Unlock();
}


status_t
BMidiEndpoint::SendRegisterRequest(bool registered)
{
	if (!roster_lock().Lock())
		return B_ERROR;
	ensure_seq();
	if (gSeq == NULL) {
		roster_lock().Unlock();
		return B_DEVICE_NOT_FOUND;
	}
	PortAddr addr;
	PortAddr* existing = addr_of(this);
	if (existing != NULL)
		addr = *existing;
	else {
		addr.client = gClient;
		addr.port = -1;
		addr.local = -1;
	}

	if (registered) {
		if (addr.local < 0) {
			unsigned caps = IsConsumer()
				? (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE)
				: (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ);
			const char* name = fName.String();
			if (name == NULL || name[0] == '\0')
				name = "Kanso";
			int port = snd_seq_create_simple_port(gSeq, name, caps,
				SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
			if (port < 0) {
				roster_lock().Unlock();
				return port;
			}
			addr.client = gClient;
			addr.local = port;
			addr.port = port;
			gPorts[this] = addr;
		}
		fIsRegistered = true;
		watch_op(this, B_MIDI_REGISTERED);
	} else {
		if (addr.local >= 0)
			snd_seq_delete_simple_port(gSeq, addr.local);
		addr.local = -1;
		gPorts[this] = addr;
		fIsRegistered = false;
		watch_op(this, B_MIDI_UNREGISTERED);
	}

	if (registered && IsProducer()) {
		BPrivate::BMidiRosterLooper::SubscribeProducer(
			static_cast<BMidiProducer*>(this));
	}
	roster_lock().Unlock();
	return B_OK;
}


status_t
BMidiEndpoint::SendChangeRequest(BMessage*)
{
	return B_OK;
}


bigtime_t
BMidiConsumer::Latency() const
{
	bigtime_t latency = 0;
	if (roster_lock().Lock()) {
		latency = fLatency;
		roster_lock().Unlock();
	}
	return latency;
}


BMidiConsumer::BMidiConsumer(const char* name)
	:
	BMidiEndpoint(name)
{
	fIsConsumer = true;
	fLatency = 0;
	fPort = 0;
}


BMidiConsumer::~BMidiConsumer()
{
}


void BMidiConsumer::_Reserved1() {}
void BMidiConsumer::_Reserved2() {}
void BMidiConsumer::_Reserved3() {}
void BMidiConsumer::_Reserved4() {}
void BMidiConsumer::_Reserved5() {}
void BMidiConsumer::_Reserved6() {}
void BMidiConsumer::_Reserved7() {}
void BMidiConsumer::_Reserved8() {}


BMidiLocalConsumer::BMidiLocalConsumer(const char* name)
	:
	BMidiConsumer(name)
{
	fIsLocal = true;
	fRefCount = 1;
	fTimeout = -1;
	fTimeoutData = NULL;
	fCurrentProducer = 0;
	fThread = -1;
	BMidiRoster::MidiRoster()->CreateLocal(this);
}


BMidiLocalConsumer::~BMidiLocalConsumer()
{
	BMidiRoster::MidiRoster()->DeleteLocal(this);
}


void
BMidiLocalConsumer::SetLatency(bigtime_t latency)
{
	if (latency < 0 || !IsValid())
		return;
	if (!roster_lock().Lock())
		return;
	fLatency = latency;
	if (gWatcher != NULL && IsRegistered()) {
		BMessenger watcher = *gWatcher;
		int32 id = fId;
		roster_lock().Unlock();
		BMessage message;
		message.what = B_MIDI_EVENT;
		message.AddInt32("be:op", B_MIDI_CHANGED_LATENCY);
		message.AddInt64("be:latency", latency);
		message.AddInt32("be:id", id);
		message.AddString("be:type", "consumer");
		watcher.SendMessage(&message);
		return;
	}
	roster_lock().Unlock();
}


int32
BMidiLocalConsumer::GetProducerID()
{
	return fCurrentProducer;
}


void
BMidiLocalConsumer::SetTimeout(bigtime_t when, void* data)
{
	if (!roster_lock().Lock())
		return;
	fTimeout = when;
	fTimeoutData = data;
	roster_lock().Unlock();
}


void
BMidiLocalConsumer::Timeout(void*)
{
}


void
BMidiLocalConsumer::Data(uchar* data, size_t length, bool atomic, bigtime_t time)
{
	fCurrentProducer = gProducerId;
	if (!atomic || data == NULL || length == 0)
		return;

	switch (data[0] & 0xf0) {
		case B_NOTE_OFF:
			if (length == 3)
				NoteOff(data[0] & 0x0f, data[1], data[2], time);
			break;
		case B_NOTE_ON:
			if (length == 3)
				NoteOn(data[0] & 0x0f, data[1], data[2], time);
			break;
		case B_KEY_PRESSURE:
			if (length == 3)
				KeyPressure(data[0] & 0x0f, data[1], data[2], time);
			break;
		case B_CONTROL_CHANGE:
			if (length == 3)
				ControlChange(data[0] & 0x0f, data[1], data[2], time);
			break;
		case B_PROGRAM_CHANGE:
			if (length == 2)
				ProgramChange(data[0] & 0x0f, data[1], time);
			break;
		case B_CHANNEL_PRESSURE:
			if (length == 2)
				ChannelPressure(data[0] & 0x0f, data[1], time);
			break;
		case B_PITCH_BEND:
			if (length == 3)
				PitchBend(data[0] & 0x0f, data[1], data[2], time);
			break;
		case 0xf0:
			switch (data[0]) {
				case B_SYS_EX_START:
					if (length >= 2 && data[length - 1] == B_SYS_EX_END)
						SystemExclusive(data + 1, length - 2, time);
					else if (length >= 1)
						SystemExclusive(data + 1, length - 1, time);
					break;
				case B_TUNE_REQUEST:
				case B_SYS_EX_END:
					if (length == 1)
						SystemCommon(data[0], 0, 0, time);
					break;
				case B_CABLE_MESSAGE:
				case B_MIDI_TIME_CODE:
				case B_SONG_SELECT:
					if (length == 2)
						SystemCommon(data[0], data[1], 0, time);
					break;
				case B_SONG_POSITION:
					if (length == 3)
						SystemCommon(data[0], data[1], data[2], time);
					break;
				case B_TIMING_CLOCK:
				case B_START:
				case B_CONTINUE:
				case B_STOP:
				case B_ACTIVE_SENSING:
					if (length == 1)
						SystemRealTime(data[0], time);
					break;
				case B_SYSTEM_RESET:
					if (length == 1)
						SystemRealTime(data[0], time);
					else if (length == 6 && data[1] == 0x51 && data[2] == 0x03) {
						int32 tempo = (data[3] << 16) | (data[4] << 8) | data[5];
						if (tempo > 0)
							TempoChange(60000000 / tempo, time);
					}
					break;
				default:
					break;
			}
			break;
		default:
			break;
	}
}


void BMidiLocalConsumer::NoteOff(uchar, uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::NoteOn(uchar, uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::KeyPressure(uchar, uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::ControlChange(uchar, uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::ProgramChange(uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::ChannelPressure(uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::PitchBend(uchar, uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::SystemExclusive(void*, size_t, bigtime_t) {}
void BMidiLocalConsumer::SystemCommon(uchar, uchar, uchar, bigtime_t) {}
void BMidiLocalConsumer::SystemRealTime(uchar, bigtime_t) {}
void BMidiLocalConsumer::TempoChange(int32, bigtime_t) {}
void BMidiLocalConsumer::AllNotesOff(bool, bigtime_t) {}

void BMidiLocalConsumer::_Reserved1() {}
void BMidiLocalConsumer::_Reserved2() {}
void BMidiLocalConsumer::_Reserved3() {}
void BMidiLocalConsumer::_Reserved4() {}
void BMidiLocalConsumer::_Reserved5() {}
void BMidiLocalConsumer::_Reserved6() {}
void BMidiLocalConsumer::_Reserved7() {}
void BMidiLocalConsumer::_Reserved8() {}


int32
BMidiLocalConsumer::EventThread()
{
	return 0;
}


status_t
BMidiProducer::Connect(BMidiConsumer* cons)
{
	if (cons == NULL)
		return B_BAD_VALUE;
	if (!IsValid() || !cons->IsValid())
		return B_ERROR;
	if (IsConnected(cons))
		return B_OK;
	if (!roster_lock().Lock())
		return B_ERROR;
	status_t err = alsa_subscribe(this, cons, true);
	roster_lock().Unlock();
	if (err != B_OK)
		return err;
	ConnectionMade(cons);
	cons->Acquire();
	if (gWatcher != NULL && roster_lock().Lock()) {
		BMessenger watcher = *gWatcher;
		int32 producer = ID();
		int32 consumer = cons->ID();
		roster_lock().Unlock();
		BMessage message;
		message.what = B_MIDI_EVENT;
		message.AddInt32("be:op", B_MIDI_CONNECTED);
		message.AddInt32("be:producer", producer);
		message.AddInt32("be:consumer", consumer);
		watcher.SendMessage(&message);
	}
	return B_OK;
}


status_t
BMidiProducer::Disconnect(BMidiConsumer* cons)
{
	if (cons == NULL)
		return B_BAD_VALUE;
	if (!IsValid() || !cons->IsValid())
		return B_ERROR;
	if (!IsConnected(cons))
		return B_OK;
	if (!roster_lock().Lock())
		return B_ERROR;
	status_t err = alsa_subscribe(this, cons, false);
	roster_lock().Unlock();
	if (err != B_OK)
		return err;
	if (ConnectionBroken(cons))
		cons->Release();
	if (gWatcher != NULL && roster_lock().Lock()) {
		BMessenger watcher = *gWatcher;
		int32 producer = ID();
		int32 consumer = cons->ID();
		roster_lock().Unlock();
		BMessage message;
		message.what = B_MIDI_EVENT;
		message.AddInt32("be:op", B_MIDI_DISCONNECTED);
		message.AddInt32("be:producer", producer);
		message.AddInt32("be:consumer", consumer);
		watcher.SendMessage(&message);
	}
	return B_OK;
}


bool
BMidiProducer::IsConnected(BMidiConsumer* cons) const
{
	bool connected = false;
	if (cons != NULL && LockProducer()) {
		connected = fConnections->HasItem(cons);
		UnlockProducer();
	}
	return connected;
}


BList*
BMidiProducer::Connections() const
{
	BList* list = new BList();
	if (LockProducer()) {
		for (int32 i = 0; i < CountConsumers(); i++) {
			BMidiConsumer* cons = ConsumerAt(i);
			cons->Acquire();
			list->AddItem(cons);
		}
		UnlockProducer();
	}
	return list;
}


BMidiProducer::BMidiProducer(const char* name)
	:
	BMidiEndpoint(name),
	fLocker("MidiProducerLock")
{
	fIsConsumer = false;
	fConnections = new BList();
}


BMidiProducer::~BMidiProducer()
{
	delete fConnections;
}


void BMidiProducer::_Reserved1() {}
void BMidiProducer::_Reserved2() {}
void BMidiProducer::_Reserved3() {}
void BMidiProducer::_Reserved4() {}
void BMidiProducer::_Reserved5() {}
void BMidiProducer::_Reserved6() {}
void BMidiProducer::_Reserved7() {}
void BMidiProducer::_Reserved8() {}


status_t
BMidiProducer::SendConnectRequest(BMidiConsumer* cons, bool connect)
{
	return connect ? Connect(cons) : Disconnect(cons);
}


void
BMidiProducer::ConnectionMade(BMidiConsumer* cons)
{
	if (cons == NULL)
		return;
	if (LockProducer()) {
		if (!fConnections->HasItem(cons))
			fConnections->AddItem(cons);
		UnlockProducer();
	}
	if (IsLocal())
		static_cast<BMidiLocalProducer*>(this)->Connected(cons);
}


bool
BMidiProducer::ConnectionBroken(BMidiConsumer* cons)
{
	if (cons == NULL)
		return false;
	bool removed = false;
	if (LockProducer()) {
		removed = fConnections->RemoveItem(cons);
		UnlockProducer();
	}
	if (removed && IsLocal())
		static_cast<BMidiLocalProducer*>(this)->Disconnected(cons);
	return removed;
}


int32
BMidiProducer::CountConsumers() const
{
	return fConnections->CountItems();
}


BMidiConsumer*
BMidiProducer::ConsumerAt(int32 index) const
{
	return static_cast<BMidiConsumer*>(fConnections->ItemAt(index));
}


bool
BMidiProducer::LockProducer() const
{
	return fLocker.Lock();
}


void
BMidiProducer::UnlockProducer() const
{
	fLocker.Unlock();
}


BMidiLocalProducer::BMidiLocalProducer(const char* name)
	:
	BMidiProducer(name)
{
	fIsLocal = true;
	fRefCount = 1;
	BMidiRoster::MidiRoster()->CreateLocal(this);
}


BMidiLocalProducer::~BMidiLocalProducer()
{
	BMidiRoster::MidiRoster()->DeleteLocal(this);
}


void BMidiLocalProducer::Connected(BMidiConsumer*) {}
void BMidiLocalProducer::Disconnected(BMidiConsumer*) {}


void
BMidiLocalProducer::SprayData(void* data, size_t length, bool atomic,
	bigtime_t time) const
{
	SprayEvent(data, length, atomic, time, false);
}


void
BMidiLocalProducer::SprayNoteOff(uchar channel, uchar note, uchar velocity,
	bigtime_t time) const
{
	if (channel >= 16)
		return;
	uchar data[3] = { (uchar)(B_NOTE_OFF + channel), note, velocity };
	SprayEvent(data, 3, true, time, false);
}


void
BMidiLocalProducer::SprayNoteOn(uchar channel, uchar note, uchar velocity,
	bigtime_t time) const
{
	if (channel >= 16)
		return;
	uchar data[3] = { (uchar)(B_NOTE_ON + channel), note, velocity };
	SprayEvent(data, 3, true, time, false);
}


void
BMidiLocalProducer::SprayKeyPressure(uchar channel, uchar note, uchar pressure,
	bigtime_t time) const
{
	if (channel >= 16)
		return;
	uchar data[3] = { (uchar)(B_KEY_PRESSURE + channel), note, pressure };
	SprayEvent(data, 3, true, time, false);
}


void
BMidiLocalProducer::SprayControlChange(uchar channel, uchar controlNumber,
	uchar controlValue, bigtime_t time) const
{
	if (channel >= 16)
		return;
	uchar data[3] = {
		(uchar)(B_CONTROL_CHANGE + channel), controlNumber, controlValue
	};
	SprayEvent(data, 3, true, time, false);
}


void
BMidiLocalProducer::SprayProgramChange(uchar channel, uchar programNumber,
	bigtime_t time) const
{
	if (channel >= 16)
		return;
	uchar data[2] = { (uchar)(B_PROGRAM_CHANGE + channel), programNumber };
	SprayEvent(data, 2, true, time, false);
}


void
BMidiLocalProducer::SprayChannelPressure(uchar channel, uchar pressure,
	bigtime_t time) const
{
	if (channel >= 16)
		return;
	uchar data[2] = { (uchar)(B_CHANNEL_PRESSURE + channel), pressure };
	SprayEvent(data, 2, true, time, false);
}


void
BMidiLocalProducer::SprayPitchBend(uchar channel, uchar lsb, uchar msb,
	bigtime_t time) const
{
	if (channel >= 16)
		return;
	uchar data[3] = { (uchar)(B_PITCH_BEND + channel), lsb, msb };
	SprayEvent(data, 3, true, time, false);
}


void
BMidiLocalProducer::SpraySystemExclusive(void* data, size_t length,
	bigtime_t time) const
{
	SprayEvent(data, length, true, time, true);
}


void
BMidiLocalProducer::SpraySystemCommon(uchar status, uchar data1, uchar data2,
	bigtime_t time) const
{
	uchar data[3] = { status, data1, data2 };
	size_t length = 3;
	if (status == B_TUNE_REQUEST || status == B_SYS_EX_END)
		length = 1;
	else if (status == B_CABLE_MESSAGE || status == B_MIDI_TIME_CODE
		|| status == B_SONG_SELECT)
		length = 2;
	else if (status != B_SONG_POSITION)
		return;
	SprayEvent(data, length, true, time, false);
}


void
BMidiLocalProducer::SpraySystemRealTime(uchar status, bigtime_t time) const
{
	if (status < B_TIMING_CLOCK)
		return;
	SprayEvent(&status, 1, true, time, false);
}


void
BMidiLocalProducer::SprayTempoChange(int32 beatsPerMinute, bigtime_t time) const
{
	if (beatsPerMinute <= 0)
		return;
	int32 tempo = 60000000 / beatsPerMinute;
	uchar data[6] = {
		0xff, 0x51, 0x03,
		(uchar)((tempo >> 16) & 0xff),
		(uchar)((tempo >> 8) & 0xff),
		(uchar)(tempo & 0xff)
	};
	SprayEvent(data, 6, true, time, false);
}


void BMidiLocalProducer::_Reserved1() {}
void BMidiLocalProducer::_Reserved2() {}
void BMidiLocalProducer::_Reserved3() {}
void BMidiLocalProducer::_Reserved4() {}
void BMidiLocalProducer::_Reserved5() {}
void BMidiLocalProducer::_Reserved6() {}
void BMidiLocalProducer::_Reserved7() {}
void BMidiLocalProducer::_Reserved8() {}


void
BMidiLocalProducer::SprayEvent(const void* data, size_t length, bool atomic,
	bigtime_t time, bool sysex) const
{
	std::vector<uint8> bytes;
	if (sysex) {
		bytes.push_back(B_SYS_EX_START);
		if (data != NULL && length > 0) {
			const uint8* raw = static_cast<const uint8*>(data);
			bytes.insert(bytes.end(), raw, raw + length);
		}
		bytes.push_back(B_SYS_EX_END);
	} else if (data != NULL && length > 0) {
		const uint8* raw = static_cast<const uint8*>(data);
		bytes.insert(bytes.end(), raw, raw + length);
	}
	if (bytes.empty())
		return;

	std::vector<BMidiLocalConsumer*> local;
	bool anyRemote = false;
	if (LockProducer()) {
		for (int32 i = 0; i < CountConsumers(); i++) {
			BMidiConsumer* cons = ConsumerAt(i);
			if (cons->IsLocal()) {
				cons->Acquire();
				local.push_back(static_cast<BMidiLocalConsumer*>(cons));
			} else
				anyRemote = true;
		}
		UnlockProducer();
	}

	gProducerId = ID();
	for (size_t i = 0; i < local.size(); i++) {
		local[i]->Data(bytes.data(), bytes.size(), atomic,
			time != 0 ? time : system_time());
		local[i]->Release();
	}
	if (anyRemote)
		alsa_send(const_cast<BMidiLocalProducer*>(this), bytes.data(),
			bytes.size());
}


BMidiEndpoint*
BMidiRoster::NextEndpoint(int32* id)
{
	if (id == NULL)
		return NULL;
	if (!roster_lock().Lock())
		return NULL;
	rescan();
	BMidiEndpoint* found = NULL;
	int32 best = 0;
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		BMidiEndpoint* endp = gEndpoints[i];
		if (!endp->IsRemote() || !endp->IsRegistered())
			continue;
		if (endp->ID() > *id && (found == NULL || endp->ID() < best)) {
			found = endp;
			best = endp->ID();
		}
	}
	if (found != NULL) {
		*id = found->ID();
		found->Acquire();
	}
	roster_lock().Unlock();
	return found;
}


BMidiProducer*
BMidiRoster::NextProducer(int32* id)
{
	BMidiEndpoint* endp;
	while ((endp = NextEndpoint(id)) != NULL) {
		if (endp->IsProducer())
			return static_cast<BMidiProducer*>(endp);
		endp->Release();
	}
	return NULL;
}


BMidiConsumer*
BMidiRoster::NextConsumer(int32* id)
{
	BMidiEndpoint* endp;
	while ((endp = NextEndpoint(id)) != NULL) {
		if (endp->IsConsumer())
			return static_cast<BMidiConsumer*>(endp);
		endp->Release();
	}
	return NULL;
}


BMidiEndpoint*
BMidiRoster::FindEndpoint(int32 id, bool localOnly)
{
	if (!roster_lock().Lock())
		return NULL;
	rescan();
	BMidiEndpoint* endp = find_id(id);
	if (endp != NULL && endp->IsRemote() && (localOnly || !endp->IsRegistered()))
		endp = NULL;
	if (endp != NULL)
		endp->Acquire();
	roster_lock().Unlock();
	return endp;
}


BMidiProducer*
BMidiRoster::FindProducer(int32 id, bool localOnly)
{
	BMidiEndpoint* endp = FindEndpoint(id, localOnly);
	if (endp != NULL && !endp->IsProducer()) {
		endp->Release();
		endp = NULL;
	}
	return static_cast<BMidiProducer*>(endp);
}


BMidiConsumer*
BMidiRoster::FindConsumer(int32 id, bool localOnly)
{
	BMidiEndpoint* endp = FindEndpoint(id, localOnly);
	if (endp != NULL && !endp->IsConsumer()) {
		endp->Release();
		endp = NULL;
	}
	return static_cast<BMidiConsumer*>(endp);
}


void
BMidiRoster::StartWatching(const BMessenger* messenger)
{
	if (messenger == NULL)
		return;
	if (!roster_lock().Lock())
		return;
	delete gWatcher;
	gWatcher = new BMessenger(*messenger);
	rescan();
	std::vector<BMidiEndpoint*> current;
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		if (gEndpoints[i]->IsRemote() && gEndpoints[i]->IsRegistered()) {
			gEndpoints[i]->Acquire();
			current.push_back(gEndpoints[i]);
		}
	}
	BMessenger watcher = *gWatcher;
	roster_lock().Unlock();
	for (size_t i = 0; i < current.size(); i++) {
		BMessage message;
		message.what = B_MIDI_EVENT;
		message.AddInt32("be:op", B_MIDI_REGISTERED);
		message.AddInt32("be:id", current[i]->ID());
		message.AddString("be:type",
			current[i]->IsConsumer() ? "consumer" : "producer");
		watcher.SendMessage(&message);
		current[i]->Release();
	}
}


void
BMidiRoster::StopWatching()
{
	if (!roster_lock().Lock())
		return;
	delete gWatcher;
	gWatcher = NULL;
	roster_lock().Unlock();
}


status_t
BMidiRoster::Register(BMidiEndpoint* endp)
{
	if (endp == NULL)
		return B_BAD_VALUE;
	return endp->Register();
}


status_t
BMidiRoster::Unregister(BMidiEndpoint* endp)
{
	if (endp == NULL)
		return B_BAD_VALUE;
	return endp->Unregister();
}


BMidiRoster*
BMidiRoster::MidiRoster()
{
	static BMidiRoster roster;
	return &roster;
}


BMidiRoster::BMidiRoster()
{
	fLooper = NULL;
	fServer = NULL;
}


BMidiRoster::~BMidiRoster()
{
}


void BMidiRoster::_Reserved1() {}
void BMidiRoster::_Reserved2() {}
void BMidiRoster::_Reserved3() {}
void BMidiRoster::_Reserved4() {}
void BMidiRoster::_Reserved5() {}
void BMidiRoster::_Reserved6() {}
void BMidiRoster::_Reserved7() {}
void BMidiRoster::_Reserved8() {}


void
BMidiRoster::CreateLocal(BMidiEndpoint* endp)
{
	if (endp == NULL || !roster_lock().Lock())
		return;
	endp->fId = gNextLocalId++;
	PortAddr addr;
	addr.client = -1;
	addr.port = -1;
	addr.local = -1;
	gPorts[endp] = addr;
	gEndpoints.push_back(endp);
	roster_lock().Unlock();
}


void
BMidiRoster::DeleteLocal(BMidiEndpoint* endp)
{
	if (endp == NULL || !roster_lock().Lock())
		return;
	if (endp->IsConsumer())
		BPrivate::BMidiRosterLooper::ForgetConsumer(
			static_cast<BMidiConsumer*>(endp));
	if (endp->IsProducer()) {
		BMidiProducer* prod = static_cast<BMidiProducer*>(endp);
		std::vector<BMidiConsumer*> consumers;
		if (prod->LockProducer()) {
			for (int32 i = 0; i < prod->CountConsumers(); i++) {
				BMidiConsumer* cons = prod->ConsumerAt(i);
				cons->Acquire();
				consumers.push_back(cons);
			}
			prod->UnlockProducer();
		}
		roster_lock().Unlock();
		for (size_t i = 0; i < consumers.size(); i++) {
			prod->Disconnect(consumers[i]);
			consumers[i]->Release();
		}
		if (!roster_lock().Lock())
			return;
	}
	PortAddr* addr = addr_of(endp);
	if (gSeq != NULL && addr != NULL && addr->local >= 0)
		snd_seq_delete_simple_port(gSeq, addr->local);
	for (size_t i = 0; i < gEndpoints.size(); i++) {
		if (gEndpoints[i] == endp) {
			gEndpoints.erase(gEndpoints.begin() + i);
			break;
		}
	}
	gPorts.erase(endp);
	endp->fIsRegistered = false;
	endp->fIsAlive = false;
	roster_lock().Unlock();
}


status_t
BMidiRoster::SendRequest(BMessage*, BMessage*)
{
	return B_ERROR;
}
