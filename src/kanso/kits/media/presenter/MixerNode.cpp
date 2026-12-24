#include <KansoSessionPaths.h>
#include "MixerNode.h"
#include "PipeWireBackend.h"

#include <Buffer.h>
#include <MediaDefs.h>
#include <ParameterWeb.h>
#include <TimeSource.h>
#include <OS.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>


namespace kanso {
namespace media {

std::atomic<uint32_t> gMixGainQ16{52428};
std::atomic<int> gMixMuted{0};

namespace {

// Same limits as Haiku's AudioMixer. The theme draws these as the
// strip labels "18 dB" and "-60 dB".
const float kDbMax = 18.0f;
const float kDbMin = -60.0f;
// 10^(-3/20) in Q16. The Setup checkbox scales the master by this.
const uint32_t kMinus3DbQ16 = 46396;

const int32 kParamMasterMute = 1;
const int32 kParamMasterGain = 2;
const int32 kParamAttenuate = 10;
const int32 kParamInputMute = 100;
const int32 kParamInputGain = 200;

std::atomic<int> gMixAttenuate{0};

struct InputSlot {
	std::atomic<int>		connected;
	std::atomic<int32_t>	sourceId;
	std::atomic<uint32_t>	gainQ16;
	std::atomic<int>		muted;
	char					name[B_MEDIA_NAME_LENGTH];
	media_format			format;
};

InputSlot gInputs[8];

void
ensure_audio_dir()
{
	mkdir(kanso_session::AudioDir().c_str(), 0700);
}


float
q16_to_db(uint32_t q16)
{
	if (q16 == 0)
		return kDbMin;
	float db = 20.0f * log10f((float)q16 / 65536.0f);
	if (db < kDbMin)
		db = kDbMin;
	if (db > kDbMax)
		db = kDbMax;
	return db;
}


uint32_t
db_to_q16(float db)
{
	if (db < kDbMin)
		db = kDbMin;
	if (db > kDbMax)
		db = kDbMax;
	double linear = pow(10.0, (double)db / 20.0);
	double q = linear * 65536.0;
	if (q < 0.0)
		q = 0.0;
	// +18 dB is about 7.94 * 65536.
	if (q > 530000.0)
		q = 530000.0;
	return (uint32_t)(q + 0.5);
}


void
format_audio(const media_format& format, char* out, size_t size)
{
	if (format.type != B_MEDIA_RAW_AUDIO) {
		snprintf(out, size, "not connected");
		return;
	}
	const char* fmt = "unknown";
	char bits[20];
	switch (format.u.raw_audio.format) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
			fmt = "float";
			break;
		case media_raw_audio_format::B_AUDIO_INT:
			if (format.u.raw_audio.valid_bits != 0)
				snprintf(bits, sizeof(bits), "%u bit",
					(unsigned)format.u.raw_audio.valid_bits);
			else
				snprintf(bits, sizeof(bits), "32 bit");
			fmt = bits;
			break;
		case media_raw_audio_format::B_AUDIO_SHORT:
			fmt = "16 bit";
			break;
		case media_raw_audio_format::B_AUDIO_CHAR:
			fmt = "8 bit";
			break;
		case media_raw_audio_format::B_AUDIO_UCHAR:
			fmt = "8 bit unsigned";
			break;
		default:
			break;
	}
	int rate = (int)(format.u.raw_audio.frame_rate + 0.05);
	int kilo = rate / 1000;
	int frac = rate % 1000;
	if (frac != 0)
		snprintf(out, size, "%d.%d kHz %s", kilo, frac / 100, fmt);
	else
		snprintf(out, size, "%d kHz %s", kilo, fmt);
}


uint32_t
master_q16()
{
	uint32_t master = gMixMuted.load() ? 0 : gMixGainQ16.load();
	if (master != 0 && gMixAttenuate.load())
		master = (uint32_t)(((uint64_t)master * kMinus3DbQ16) >> 16);
	return master;
}

}  // namespace


uint32_t
mixer_master_q16()
{
	return master_q16();
}


uint32_t
mixer_gain_for_source(int32_t sourceId)
{
	uint32_t master = master_q16();
	if (master == 0)
		return 0;
	for (int i = 0; i < 8; i++) {
		if (!gInputs[i].connected.load())
			continue;
		if (gInputs[i].sourceId.load() != sourceId)
			continue;
		if (gInputs[i].muted.load())
			return 0;
		uint32_t gain = gInputs[i].gainQ16.load();
		return (uint32_t)(((uint64_t)master * gain) >> 16);
	}
	return master;
}


MixerNode::MixerNode()
	:
	BMediaNode("Audio mixer"),
	BBufferConsumer(B_MEDIA_RAW_AUDIO),
	BControllable(),
	BMediaEventLooper()
{
	memset(fConnected, 0, sizeof(fConnected));
	for (int i = 0; i < 8; i++) {
		gInputs[i].connected.store(0);
		gInputs[i].sourceId.store(-1);
		gInputs[i].gainQ16.store(65536);
		gInputs[i].muted.store(0);
		gInputs[i].name[0] = '\0';
		memset(&gInputs[i].format, 0, sizeof(gInputs[i].format));
	}
	AddNodeKind(B_SYSTEM_MIXER | B_PHYSICAL_OUTPUT | B_CONTROLLABLE);
	RebuildWeb();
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
	gInputs[where.id].format = withFormat;
	gInputs[where.id].sourceId.store(producer.id);
	gInputs[where.id].connected.store(1);
	const char* title = NULL;
	if (input != NULL && input->name[0] != '\0'
		&& strcmp(input->name, "XXX some default name") != 0)
		title = input->name;
	char fallback[B_MEDIA_NAME_LENGTH];
	if (title == NULL) {
		snprintf(fallback, sizeof(fallback), "Input %" B_PRId32, where.id);
		title = fallback;
	}
	snprintf(gInputs[where.id].name, sizeof(gInputs[where.id].name), "%s",
		title);
	if (input != NULL) {
		input->node = Node();
		input->source = producer;
		input->destination = where;
		input->format = withFormat;
		snprintf(input->name, sizeof(input->name), "%s",
			gInputs[where.id].name);
	}
	RebuildWeb();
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
	gInputs[where.id].connected.store(0);
	gInputs[where.id].sourceId.store(-1);
	RebuildWeb();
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
	gInputs[consumer.id].format = format;
	RebuildWeb();
	return B_OK;
}


status_t
MixerNode::GetParameterValue(int32 id, bigtime_t* lastChange, void* value,
	size_t* ioSize)
{
	if (lastChange == NULL || value == NULL || ioSize == NULL)
		return B_BAD_VALUE;
	*lastChange = system_time();
	if (id == kParamMasterMute || id == kParamAttenuate
		|| (id >= kParamInputMute && id < kParamInputMute + 8)) {
		if (*ioSize < sizeof(int32)) {
			*ioSize = sizeof(int32);
			return B_NO_MEMORY;
		}
		int32 flag = 0;
		if (id == kParamMasterMute)
			flag = gMixMuted.load();
		else if (id == kParamAttenuate)
			flag = gMixAttenuate.load();
		else
			flag = gInputs[id - kParamInputMute].muted.load();
		memcpy(value, &flag, sizeof(flag));
		*ioSize = sizeof(flag);
		return B_OK;
	}
	if (id == kParamMasterGain
		|| (id >= kParamInputGain && id < kParamInputGain + 8)) {
		if (*ioSize < sizeof(float)) {
			*ioSize = sizeof(float);
			return B_NO_MEMORY;
		}
		uint32_t q16 = id == kParamMasterGain
			? gMixGainQ16.load()
			: gInputs[id - kParamInputGain].gainQ16.load();
		float db = q16_to_db(q16);
		memcpy(value, &db, sizeof(db));
		*ioSize = sizeof(db);
		return B_OK;
	}
	return B_BAD_INDEX;
}


void
MixerNode::WriteVolumeFile(uint32_t q16)
{
	ensure_audio_dir();
	// Line 1 stays a 0..100 percent. Audio policy reads that with atoi.
	// Line 2 is the Q16 the slider last wrote, so a value above unity
	// (the percent caps at 100) is not pulled back to 80 by reload.
	int percent = (int)(((uint64_t)q16 * 100u) / 65536u);
	if (percent < 0)
		percent = 0;
	if (percent > 100)
		percent = 100;
	FILE* file = fopen(kanso_session::AudioFile("volume").c_str(), "w");
	if (file == NULL)
		return;
	fprintf(file, "%d\nq16 %u\n", percent, q16);
	fclose(file);
}


void
MixerNode::SetParameterValue(int32 id, bigtime_t when, const void* value,
	size_t size)
{
	(void)when;
	if (value == NULL)
		return;
	if (id == kParamMasterMute && size >= sizeof(int32)) {
		int32 muted = 0;
		memcpy(&muted, value, sizeof(muted));
		gMixMuted.store(muted != 0 ? 1 : 0);
		return;
	}
	if (id == kParamAttenuate && size >= sizeof(int32)) {
		int32 on = 0;
		memcpy(&on, value, sizeof(on));
		gMixAttenuate.store(on != 0 ? 1 : 0);
		return;
	}
	if (id >= kParamInputMute && id < kParamInputMute + 8
		&& size >= sizeof(int32)) {
		int32 muted = 0;
		memcpy(&muted, value, sizeof(muted));
		gInputs[id - kParamInputMute].muted.store(muted != 0 ? 1 : 0);
		return;
	}
	if (id == kParamMasterGain && size >= sizeof(float)) {
		float db = 0;
		memcpy(&db, value, sizeof(db));
		uint32_t q16 = db_to_q16(db);
		gMixGainQ16.store(q16);
		WriteVolumeFile(q16);
		return;
	}
	if (id >= kParamInputGain && id < kParamInputGain + 8
		&& size >= sizeof(float)) {
		float db = 0;
		memcpy(&db, value, sizeof(db));
		gInputs[id - kParamInputGain].gainQ16.store(db_to_q16(db));
	}
}


void
MixerNode::RebuildWeb()
{
	// The theme turns one subgroup into one vertical strip, and a second
	// top-level group into the Setup tab. That is the Haiku mixer window.
	BParameterWeb* web = new BParameterWeb();
	BParameterGroup* gain = web->MakeGroup("Gain controls");
	BParameterGroup* master = gain->MakeGroup("");
	media_format device;
	memset(&device, 0, sizeof(device));
	device.type = B_MEDIA_RAW_AUDIO;
	device.u.raw_audio.frame_rate = 48000;
	device.u.raw_audio.format = media_raw_audio_format::B_AUDIO_SHORT;
	char formatText[64];
	format_audio(device, formatText, sizeof(formatText));
	master->MakeNullParameter(3000, B_MEDIA_RAW_AUDIO, "Master output",
		B_WEB_BUFFER_INPUT);
	master->MakeNullParameter(3001, B_MEDIA_RAW_AUDIO, formatText, B_GENERIC);
	master->MakeDiscreteParameter(kParamMasterMute, B_MEDIA_RAW_AUDIO, "Mute",
		B_MUTE);
	master->MakeContinuousParameter(kParamMasterGain, B_MEDIA_RAW_AUDIO,
		"Gain", B_MASTER_GAIN, "dB", kDbMin, kDbMax, 0.1f);
	master->MakeNullParameter(3002, B_MEDIA_RAW_AUDIO, "To output",
		B_WEB_BUFFER_OUTPUT);

	for (int i = 0; i < 8; i++) {
		if (!gInputs[i].connected.load())
			continue;
		BParameterGroup* column = gain->MakeGroup("");
		const char* title = gInputs[i].name[0] != '\0'
			? gInputs[i].name : "Input";
		format_audio(gInputs[i].format, formatText, sizeof(formatText));
		column->MakeNullParameter(3100 + i, B_MEDIA_RAW_AUDIO, title,
			B_WEB_BUFFER_INPUT);
		column->MakeNullParameter(3200 + i, B_MEDIA_RAW_AUDIO, formatText,
			B_GENERIC);
		column->MakeDiscreteParameter(kParamInputMute + i, B_MEDIA_RAW_AUDIO,
			"Mute", B_MUTE);
		column->MakeContinuousParameter(kParamInputGain + i, B_MEDIA_RAW_AUDIO,
			"Gain", B_GAIN, "dB", kDbMin, kDbMax, 0.1f);
		column->MakeNullParameter(3300 + i, B_MEDIA_RAW_AUDIO, "To master",
			B_WEB_BUFFER_OUTPUT);
	}

	BParameterGroup* setup = web->MakeGroup("Setup");
	BParameterGroup* setupRow = setup->MakeGroup("");
	setupRow->MakeDiscreteParameter(kParamAttenuate, B_MEDIA_RAW_AUDIO,
		"Attenuate mixer output by 3 dB", B_ENABLE);
	SetParameterWeb(web);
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
