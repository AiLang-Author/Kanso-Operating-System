// The system mixer. Eight raw-audio inputs. Samples travel on the
// connection ring; BufferReceived only recycles the Kanso buffer.
#ifndef KANSO_MIXER_NODE_H
#define KANSO_MIXER_NODE_H

#include <BufferConsumer.h>
#include <Controllable.h>
#include <MediaEventLooper.h>

#include <atomic>
#include <stdint.h>


namespace kanso {
namespace media {

// 65536 is unity. The device thread reads these.
extern std::atomic<uint32_t> gMixGainQ16;
extern std::atomic<int> gMixMuted;

// Master gain after mute and the 3 dB setup attenuate.
uint32_t mixer_master_q16();
// Master times the gain of the mixer input whose producer source id matches.
// An unknown source gets the master gain.
uint32_t mixer_gain_for_source(int32_t sourceId);

class MixerNode : public BBufferConsumer, public BControllable,
	public BMediaEventLooper {
public:
								MixerNode();

	// Unique final overriders. WaitForMessage already called the
	// consumer and controllable handlers, so HandleMessage does not.
	virtual	BMediaAddOn*		AddOn(int32* internalID) const;
	virtual	status_t			HandleMessage(int32 message,
									const void* data, size_t size);

protected:
	virtual	status_t			AcceptFormat(
									const media_destination& destination,
									media_format* format);
	virtual	status_t			GetNextInput(int32* cookie,
									media_input* input);
	virtual	void				DisposeInputCookie(int32 cookie);
	virtual	void				BufferReceived(BBuffer* buffer);
	virtual	void				ProducerDataStatus(
									const media_destination& forWhom,
									int32 status, bigtime_t atPerformanceTime);
	virtual	status_t			GetLatencyFor(
									const media_destination& forWhom,
									bigtime_t* latency,
									media_node_id* timesource);
	virtual	status_t			Connected(const media_source& producer,
									const media_destination& where,
									const media_format& withFormat,
									media_input* input);
	virtual	void				Disconnected(const media_source& producer,
									const media_destination& where);
	virtual	status_t			FormatChanged(const media_source& producer,
									const media_destination& consumer,
									int32 changeTag,
									const media_format& format);
	virtual	status_t			GetParameterValue(int32 id,
									bigtime_t* lastChange, void* value,
									size_t* ioSize);
	virtual	void				SetParameterValue(int32 id, bigtime_t when,
									const void* value, size_t size);
	virtual	void				HandleEvent(const media_timed_event* event,
									bigtime_t lateness, bool realTimeEvent);

private:
			void				ForceFormat(media_format* format);
			void				WriteVolumeFile(uint32_t q16);
			void				RebuildWeb();

			bool				fConnected[8];
			media_source		fSource[8];
			media_format		fFormat[8];
};

}  // namespace media
}  // namespace kanso

#endif
