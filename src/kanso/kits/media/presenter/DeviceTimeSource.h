// Device clock. Performance time is frames the device has consumed, plus the
// time it stood still.
// Clients in other teams import the page from service timesource-<id>.
#ifndef KANSO_DEVICE_TIME_SOURCE_H
#define KANSO_DEVICE_TIME_SOURCE_H

#include <MediaEventLooper.h>
#include <TimeSource.h>


namespace kanso {
namespace media {

class DeviceTimeSource : public BTimeSource, public BMediaEventLooper {
public:
								DeviceTimeSource();

			// Skips a publish whose device time or real time did not
			// move, so PublishTime is not asked to record a zero drift.
			void				Publish(bigtime_t device,
									bigtime_t real);

	// BMediaNode is a virtual base of both parents. These are the
	// unique final overriders. HandleMessage stays empty because
	// WaitForMessage already dispatched to BTimeSource.
	virtual	BMediaAddOn*		AddOn(int32* internalID) const;
	virtual	void				SetRunMode(run_mode mode);
	virtual	status_t			HandleMessage(int32 message,
									const void* data, size_t size);

protected:
	virtual	void				NodeRegistered();
	virtual	status_t			TimeSourceOp(const time_source_op_info& op,
									void* reserved);
	virtual	void				HandleEvent(const media_timed_event* event,
									bigtime_t lateness, bool realTimeEvent);

private:
	static	void*				Serve(void* self);
			void				ServeArea();

			bigtime_t			fLastDevice;
			bigtime_t			fLastPerformance;
			bigtime_t			fLastReal;
			bigtime_t			fOffset;
};

}  // namespace media
}  // namespace kanso

#endif
