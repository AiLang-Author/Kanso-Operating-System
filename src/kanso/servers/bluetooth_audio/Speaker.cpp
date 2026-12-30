#include "Speaker.h"

#include "BluetoothSocket.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>

#include <pipewire/impl.h>
#include <spa/node/node.h>
#include <spa/param/audio/raw.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>


namespace {

const uint16 kPsm = 25;
// A headset that calls normally sets up the sound itself. If it does not,
// this side does.
const int kItsTurn = 2000;
const int kSetupTime = 10000;

// linux/ does not export the Bluetooth socket ABI. These are its values.
const int kSolL2cap = 6;
const int kL2capOptions = 1;

struct L2capOptions {
	uint16			sendSize;
	uint16			receiveSize;
	uint16			flushAfter;
	uint8			mode;
	uint8			checksum;
	uint8			tries;
	uint16			window;
};


bool
ParseAddress(const std::string& text, bdaddr_t* address)
{
	unsigned int byte[6];
	if (sscanf(text.c_str(), "%02x:%02x:%02x:%02x:%02x:%02x", &byte[0],
			&byte[1], &byte[2], &byte[3], &byte[4], &byte[5]) != 6)
		return false;
	for (int i = 0; i < 6; i++)
		address->b[5 - i] = (uint8)byte[i];
	return true;
}


uint16
PacketSize(int channel)
{
	L2capOptions options = {};
	socklen_t size = sizeof(options);
	// 672 is what every device takes when nothing was agreed.
	if (getsockopt(channel, kSolL2cap, kL2capOptions, &options, &size) != 0
		|| options.sendSize < 48)
		return 672;
	return options.sendSize;
}


Avdtp::Bytes
OurFormats()
{
	uint8 caps[A2DP_MAX_CAPS_SIZE];
	int size = a2dp_codec_sbc.fill_caps(&a2dp_codec_sbc, 0, caps);
	return Avdtp::Bytes(caps, caps + std::max(size, 0));
}


bool
ChooseFormat(const Avdtp::Bytes& offered, Avdtp::Bytes* chosen)
{
	uint8 config[A2DP_MAX_CAPS_SIZE];
	// The sound graph runs at 48 kHz, so that rate needs no conversion.
	struct media_codec_audio_info wanted = { 48000, 2 };
	int size = a2dp_codec_sbc.select_config(&a2dp_codec_sbc, 0,
		offered.data(), offered.size(), &wanted, NULL, config);
	if (size <= 0)
		return false;
	chosen->assign(config, config + size);
	return true;
}

}


Speaker::Speaker(const std::string& address, const std::string& name,
	int channel, bool dialled, const MainCaller& main,
	const std::function<void(Speaker*)>& ended)
	:
	fAddress(address),
	fName(name.empty() ? "Bluetooth speaker" : name),
	fMain(main),
	fEnded(ended),
	fChannel(channel),
	fDialled(dialled),
	fWake(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)),
	fQuit(false),
	fPlaying(false),
	fSound(-1),
	fWantsSound(false),
	fLink(channel, OurFormats(), ChooseFormat),
	fAlive(std::make_shared<bool>(true)),
	fContext(NULL),
	fCore(NULL),
	fDevice(),
	fTransport(),
	fUsable(false),
	fVolume(-1),
	fHandle(NULL),
	fNode(NULL),
	fProxy(NULL)
{
	fThread = std::thread(&Speaker::_Run, this);
}


Speaker::~Speaker()
{
	Detach();
	fQuit = true;
	eventfd_write(fWake, 1);
	// Ends a question the device has not answered.
	shutdown(fChannel, SHUT_RDWR);
	fThread.join();
	if (fSound >= 0)
		close(fSound);
	close(fChannel);
	close(fWake);
}


std::string
Speaker::NodeName() const
{
	std::string name = "bluetooth_output." + fAddress;
	std::replace(name.begin(), name.end(), ':', '_');
	return name;
}


bool
Speaker::TakeSound(int channel)
{
	if (!fWantsSound.exchange(false))
		return false;
	fSound = channel;
	eventfd_write(fWake, 1);
	return true;
}


// Answers the device until something happens or the time is up. False when
// this speaker is done.
bool
Speaker::_Wait(int milliseconds)
{
	struct pollfd waiting[2] = {
		{ fChannel, POLLIN, 0 }, { fWake, POLLIN, 0 }
	};
	if (poll(waiting, 2, milliseconds) < 0 && errno != EINTR)
		return false;
	if (waiting[1].revents != 0) {
		eventfd_t count;
		eventfd_read(fWake, &count);
	}
	if (waiting[0].revents != 0)
		fLink.Serve(0);
	return !fQuit && fLink.GetState() != Avdtp::kGone;
}


bool
Speaker::_Connect()
{
	bool itsTurn = !fDialled;
	fWantsSound = itsTurn;
	const int kStep = 100;
	for (int waited = 0; itsTurn && fLink.GetState() == Avdtp::kIdle
			&& waited < kItsTurn; waited += kStep) {
		if (!_Wait(kStep))
			return false;
	}
	if (fLink.GetState() == Avdtp::kIdle) {
		itsTurn = false;
		fWantsSound = false;
		status_t status = fLink.Open();
		if (status == B_BUSY) {
			// It started just now.
			itsTurn = true;
			fWantsSound = true;
		} else if (status != B_OK) {
			fprintf(stderr, "bluetooth_audio: %s: no usable sound input (%s)\n",
				fName.c_str(), strerror(-status));
			return false;
		}
	}
	for (int waited = 0; itsTurn && waited < kSetupTime
			&& (fLink.GetState() < Avdtp::kOpen || fSound < 0);
			waited += kStep) {
		if (!_Wait(kStep))
			return false;
	}
	fWantsSound = false;
	if (!itsTurn) {
		bdaddr_t address;
		if (!ParseAddress(fAddress, &address))
			return false;
		int fd = Bluetooth::DialL2cap(address, kPsm);
		if (fd < 0) {
			fprintf(stderr, "bluetooth_audio: %s: no sound channel (%s)\n",
				fName.c_str(), strerror(-fd));
			return false;
		}
		fSound = fd;
	}
	return fSound >= 0 && fLink.GetState() >= Avdtp::kOpen;
}


void
Speaker::_OnMain(const std::function<void()>& what)
{
	std::weak_ptr<bool> alive = fAlive;
	fMain([alive, what] {
		if (!alive.expired())
			what();
	});
}


void
Speaker::_Report(enum spa_bt_transport_state state)
{
	_OnMain([this, state] {
		// What the output wants may have changed since.
		if (fHandle != NULL
			&& fTransport.state == SPA_BT_TRANSPORT_STATE_PENDING)
			spa_bt_transport_set_state(&fTransport, state);
	});
}


void
Speaker::_Run()
{
	if (_Connect()) {
		_OnMain([this] { _Ready(); });
		int32 delay = -1;
		bool started = false;
		while (fLink.GetState() >= Avdtp::kOpen) {
			if (fLink.Delay() != delay) {
				delay = fLink.Delay();
				_OnMain([this, delay] {
					spa_bt_transport_set_delay(&fTransport, delay);
				});
			}
			bool playing = fPlaying;
			if (playing && !started) {
				started = fLink.Start() == B_OK;
				_Report(started ? SPA_BT_TRANSPORT_STATE_ACTIVE
					: SPA_BT_TRANSPORT_STATE_ERROR);
				if (!started)
					fPlaying = false;
				continue;
			}
			if (!playing && started) {
				started = false;
				fLink.Suspend();
				continue;
			}
			// Some headsets rest on their own, for a call or a voice
			// message. Go on when they can.
			if (started && fLink.GetState() == Avdtp::kOpen) {
				if (!_Wait(1000))
					break;
				if (fPlaying && fLink.GetState() == Avdtp::kOpen)
					fLink.Start();
				continue;
			}
			if (!_Wait(-1))
				break;
		}
		if (fQuit)
			fLink.Close();
	}
	_OnMain([this] { fEnded(this); });
}


// The sink asks for the device, on the main loop.
void
Speaker::_Play(void* self, bool on)
{
	Speaker* speaker = (Speaker*)self;
	speaker->fPlaying = on;
	eventfd_write(speaker->fWake, 1);
}


void
Speaker::_Ready()
{
	fFormat = fLink.Format();
	fDevice.name = fName.c_str();
	fTransport.device = &fDevice;
	fTransport.media_codec = &a2dp_codec_sbc;
	fTransport.configuration = fFormat.data();
	fTransport.configuration_len = (int)fFormat.size();
	fTransport.fd = fSound;
	fTransport.write_mtu = PacketSize(fSound);
	fTransport.play = _Play;
	fTransport.data = this;
	spa_hook_list_init(&fTransport.listener_list);
	fUsable = true;
	_AddOutput();
}


void
Speaker::Attach(struct pw_context* context, struct pw_core* core)
{
	fContext = context;
	fCore = core;
	_AddOutput();
}


void
Speaker::_AddOutput()
{
	if (!fUsable || fCore == NULL || fHandle != NULL)
		return;

	char pointer[64];
	snprintf(pointer, sizeof(pointer), "pointer:%p", (void*)&fTransport);
	struct spa_dict_item item = SPA_DICT_ITEM_INIT("api.bluez5.transport",
		pointer);
	struct spa_dict info = SPA_DICT_INIT(&item, 1);
	uint32_t supportCount = 0;
	const struct spa_support* support = pw_context_get_support(fContext,
		&supportCount);
	fHandle = (struct spa_handle*)calloc(1,
		spa_handle_factory_get_size(&spa_media_sink_factory, &info));
	void* sink = NULL;
	if (fHandle == NULL || spa_handle_factory_init(&spa_media_sink_factory,
			fHandle, &info, support, supportCount) < 0) {
		free(fHandle);
		fHandle = NULL;
		return;
	}
	spa_handle_get_interface(fHandle, SPA_TYPE_INTERFACE_Node, &sink);

	snprintf(pointer, sizeof(pointer), "pointer:%p", sink);
	struct pw_impl_factory* factory = pw_context_find_factory(fContext,
		"adapter");
	if (factory != NULL) {
		// The same shape the sound cards get in AudioGraph.cpp.
		struct pw_properties* properties = pw_properties_new(
			"adapt.follower.spa-node", pointer,
			PW_KEY_NODE_NAME, NodeName().c_str(),
			PW_KEY_NODE_DESCRIPTION, fName.c_str(),
			PW_KEY_MEDIA_CLASS, "Audio/Sink",
			PW_KEY_NODE_SUSPEND_ON_IDLE, "true",
			"adapter.auto-port-config", "{ mode = dsp monitor = false "
				"control = false position = preserve }",
			NULL);
		fNode = (struct pw_impl_node*)pw_impl_factory_create_object(factory,
			NULL, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, properties, 0);
	}
	if (fNode != NULL) {
		pw_impl_node_set_active(fNode, true);
		fProxy = pw_core_export(fCore, PW_TYPE_INTERFACE_Node, NULL, fNode, 0);
	}
	if (fProxy == NULL) {
		fprintf(stderr, "bluetooth_audio: %s: PipeWire refused the output "
			"(%s)\n", fName.c_str(), strerror(errno));
		pw_core* core = fCore;
		Detach();
		fCore = core;
	} else
		_ApplyVolume();
}


void
Speaker::SetVolume(int percent)
{
	percent = std::min(std::max(percent, 0), 100);
	if (percent == fVolume)
		return;
	fVolume = percent;
	_ApplyVolume();
}


void
Speaker::_ApplyVolume()
{
	if (fNode == NULL || fVolume < 0)
		return;
	// Cubed, so that the middle of the slider sounds like the middle.
	float level = fVolume / 100.0f;
	level = level * level * level;
	float levels[2] = { level, level };
	// A mono speaker has one channel; the converter ignores the second.
	uint8 buffer[256];
	struct spa_pod_builder builder;
	spa_pod_builder_init(&builder, buffer, sizeof(buffer));
	const struct spa_pod* props = (const struct spa_pod*)
		spa_pod_builder_add_object(&builder,
			SPA_TYPE_OBJECT_Props, SPA_PARAM_Props,
			SPA_PROP_channelVolumes, SPA_POD_Array(sizeof(float),
				SPA_TYPE_Float, 2, levels));
	int status = spa_node_set_param(pw_impl_node_get_implementation(fNode),
		SPA_PARAM_Props, 0, props);
	if (status < 0) {
		fprintf(stderr, "bluetooth_audio: %s: no volume (%s)\n",
			fName.c_str(), strerror(-status));
	}
}


void
Speaker::Detach()
{
	fCore = NULL;
	if (fProxy != NULL)
		pw_proxy_destroy(fProxy);
	if (fNode != NULL)
		pw_impl_node_destroy(fNode);
	if (fHandle != NULL) {
		spa_handle_clear(fHandle);
		free(fHandle);
	}
	fProxy = NULL;
	fNode = NULL;
	fHandle = NULL;
}
