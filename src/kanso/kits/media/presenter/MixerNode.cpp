#include "MixerNode.h"
#include "PipeWireBackend.h"

#include <Buffer.h>
#include <ParameterWeb.h>
#include <TimeSource.h>
#include <OS.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>


namespace kanso {
namespace media {

std::atomic<uint32_t> gMixGainQ16{52428};
std::atomic<int> gMixMuted{0};

namespace {

void
ensure_audio_dir()
{
	mkdir("/var/kanso", 0755);
	mkdir("/var/kanso/audio", 0755);
}

}  // namespace


MixerNode::MixerNode()
	:
	BMediaNode("Audio mixer"),
	BBufferConsumer(B_MEDIA_RAW_AUDIO),
	BControllable(),
	BMediaEventLooper()
{
	memset(fConnected, 0, sizeof(fConnected));
	AddNodeKind(B_SYSTEM_MIXER | B_PHYSICAL_OUTPUT | B_CONTROLLABLE);
	BParameterWeb* web = new BParameterWeb();
	BParameterGroup* group = web->MakeGroup("Mixer");
	BDiscreteParameter* mute = group->MakeDiscreteParameter(1,
		B_MEDIA_RAW_AUDIO, "Mute", B_MUTE);
	if (mute != NULL) {
		mute->AddItem(0, "Off");
		mute->AddItem(1, "On");
	}
	group->MakeContinuousParameter(2, B_MEDIA_RAW_AUDIO, "Master",
		B_MASTER_GAIN, "", 0.0f, 1.0f, 0.01f);
	group->MakeContinuousParameter(3, B_MEDIA_RAW_AUDIO, "Gain", B_GAIN, "",
		0.0f, 1.0f, 0.01f);
	SetParameterWeb(web);
}


BMediaAddOn*
MixerNode::AddOn(int32* internalID) const
{
	if (internalID != NULL)
		*internalID = 0;
	return NULL;
}


status_t
MixerNode::HandleMessage(int32 message, const void* data, size_t size)
{
	(void)message;
	(void)data;
	(void)size;
	return B_ERROR;
}


void
MixerNode::ForceFormat(media_format* format)
{
	format->type = B_MEDIA_RAW_AUDIO;
	format->u.raw_audio.frame_rate = 48000;
	format->u.raw_audio.channel_count = 2;
	format->u.raw_audio.format = media_raw_audio_format::B_AUDIO_SHORT;
	format->u.raw_audio.byte_order = B_MEDIA_LITTLE_ENDIAN;
	format->u.raw_audio.buffer_size = 1024;
}


status_t
MixerNode::AcceptFormat(const media_destination& destination,
	media_format* format)
{
	if (format == NULL)
		return B_BAD_VALUE;
	if (destination.id < 0 || destination.id >= 8)
		return B_MEDIA_BAD_DESTINATION;
	if (format->type != B_MEDIA_RAW_AUDIO && format->type != B_MEDIA_UNKNOWN_TYPE)
		return B_MEDIA_BAD_FORMAT;
	ForceFormat(format);
	return B_OK;
}


status_t
MixerNode::GetNextInput(int32* cookie, media_input* input)
{
	if (cookie == NULL || input == NULL)
		return B_BAD_VALUE;
	if (*cookie < 0 || *cookie >= 8)
		return B_BAD_INDEX;
	int32 index = *cookie;
	*cookie = index + 1;
	memset(input, 0, sizeof(*input));
	input->node = Node();
	input->destination.port = ControlPort();
	input->destination.id = index;
	input->destination.SetTeam(Node().Team());
	if (fConnected[index]) {
		input->source = fSource[index];
		input->format = fFormat[index];
	} else {
		input->source = media_source::null;
		ForceFormat(&input->format);
	}
	snprintf(input->name, sizeof(input->name), "Input %" B_PRId32, index);
	return B_OK;
}


void
MixerNode::DisposeInputCookie(int32 cookie)
{
	(void)cookie;
}


void
MixerNode::BufferReceived(BBuffer* buffer)
{
	if (buffer != NULL)
		buffer->Recycle();
}


void
MixerNode::ProducerDataStatus(const media_destination& forWhom, int32 status,
	bigtime_t atPerformanceTime)
{
	(void)forWhom;
	(void)status;
	(void)atPerformanceTime;
}


status_t
MixerNode::GetLatencyFor(const media_destination& forWhom, bigtime_t* latency,
	media_node_id* timesource)
{
	(void)forWhom;
	if (latency == NULL || timesource == NULL)
		return B_BAD_VALUE;
	// PipeWire's measured delay once playback runs; one 256-frame mix
	// period (5.3 ms) before the first playback callback.
	bigtime_t measured = pw_output_latency();
	*latency = measured > 0 ? measured : 5333;
	*timesource = TimeSource() != NULL ? TimeSource()->ID() : 0;
	return B_OK;
}


status_t
MixerNode::Connected(const media_source& producer,
	const media_destination& where, const media_format& withFormat,
	media_input* input)
{
	if (where.id < 0 || where.id >= 8)
		return B_MEDIA_BAD_DESTINATION;
	fConnected[where.id] = true;
	fSource[where.id] = producer;
	fFormat[where.id] = withFormat;
	if (input != NULL) {
		input->node = Node();
		input->source = producer;
		input->destination = where;
		input->format = withFormat;
		snprintf(input->name, sizeof(input->name), "Input %" B_PRId32,
			where.id);
	}
	return B_OK;
}


void
MixerNode::Disconnected(const media_source& producer,
	const media_destination& where)
{
	(void)producer;
	if (where.id < 0 || where.id >= 8)
		return;
	fConnected[where.id] = false;
	fSource[where.id] = media_source::null;
}


status_t
MixerNode::FormatChanged(const media_source& producer,
	const media_destination& consumer, int32 changeTag,
	const media_format& format)
{
	(void)producer;
	(void)changeTag;
	if (consumer.id < 0 || consumer.id >= 8)
		return B_MEDIA_BAD_DESTINATION;
	fFormat[consumer.id] = format;
	return B_OK;
}


status_t
MixerNode::GetParameterValue(int32 id, bigtime_t* lastChange, void* value,
	size_t* ioSize)
{
	if (lastChange == NULL || value == NULL || ioSize == NULL)
		return B_BAD_VALUE;
	*lastChange = system_time();
	if (id == 1) {
		if (*ioSize < sizeof(int32)) {
			*ioSize = sizeof(int32);
			return B_NO_MEMORY;
		}
		int32 muted = gMixMuted.load();
		memcpy(value, &muted, sizeof(muted));
		*ioSize = sizeof(muted);
		return B_OK;
	}
	if (id == 2 || id == 3) {
		if (*ioSize < sizeof(float)) {
			*ioSize = sizeof(float);
			return B_NO_MEMORY;
		}
		float gain = (float)gMixGainQ16.load() / 65536.0f;
		memcpy(value, &gain, sizeof(gain));
		*ioSize = sizeof(gain);
		return B_OK;
	}
	return B_BAD_INDEX;
}


void
MixerNode::WriteVolumeFile(int percent)
{
	ensure_audio_dir();
	FILE* file = fopen("/var/kanso/audio/volume", "w");
	if (file == NULL)
		return;
	fprintf(file, "%d\n", percent);
	fclose(file);
}


void
MixerNode::SetParameterValue(int32 id, bigtime_t when, const void* value,
	size_t size)
{
	(void)when;
	if (value == NULL)
		return;
	if (id == 1 && size >= sizeof(int32)) {
		int32 muted = 0;
		memcpy(&muted, value, sizeof(muted));
		gMixMuted.store(muted != 0 ? 1 : 0);
		return;
	}
	if ((id == 2 || id == 3) && size >= sizeof(float)) {
		float gain = 0;
		memcpy(&gain, value, sizeof(gain));
		if (gain < 0.0f)
			gain = 0.0f;
		if (gain > 1.0f)
			gain = 1.0f;
		gMixGainQ16.store((uint32_t)(gain * 65536.0f));
		WriteVolumeFile((int)(gain * 100.0f + 0.5f));
	}
}


void
MixerNode::HandleEvent(const media_timed_event* event, bigtime_t lateness,
	bool realTimeEvent)
{
	(void)event;
	(void)lateness;
	(void)realTimeEvent;
}

}  // namespace media
}  // namespace kanso
