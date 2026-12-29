#include "DeviceTimeSource.h"

#include "ServiceFd.h"
#include "area/kanso_area.h"

#include <OS.h>

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>


namespace kanso {
namespace media {

namespace {

constexpr uint32_t kTimeSourceMagic = 0x54535243;
// More than the jitter of a playback callback.
constexpr bigtime_t kClockJump = 100000;

}  // namespace


DeviceTimeSource::DeviceTimeSource()
	:
	BMediaNode("Device clock"),
	BTimeSource(),
	BMediaEventLooper(),
	fLastDevice(-1),
	fLastPerformance(-1),
	fLastReal(-1),
	fOffset(0)
{
	AddNodeKind(B_TIME_SOURCE);
}


void
DeviceTimeSource::Publish(bigtime_t device, bigtime_t real)
{
	if (device == fLastDevice || real == fLastReal)
		return;
	// The device stands still while nothing plays, and starts again at 0
	// with a new stream. Clients run on from the last publish meanwhile, so
	// a clock that fell back would hold their sound for that long.
	if (fLastReal >= 0) {
		bigtime_t expected = fLastPerformance + (real - fLastReal);
		bigtime_t jump = device + fOffset - expected;
		if (jump > kClockJump || jump < -kClockJump)
			fOffset = expected - device;
	}
	fLastDevice = device;
	bigtime_t performance = device + fOffset;
	fLastPerformance = performance;
	fLastReal = real;
	PublishTime(performance, real, 1.0f);
}


void
DeviceTimeSource::NodeRegistered()
{
	BMediaEventLooper::NodeRegistered();
	pthread_t thread;
	if (pthread_create(&thread, NULL, Serve, this) == 0)
		pthread_detach(thread);
	Publish(0, system_time());
}


BMediaAddOn*
DeviceTimeSource::AddOn(int32* internalID) const
{
	if (internalID != NULL)
		*internalID = 0;
	return NULL;
}


void
DeviceTimeSource::SetRunMode(run_mode mode)
{
	BMediaEventLooper::SetRunMode(mode);
	BTimeSource::SetRunMode(mode);
}


status_t
DeviceTimeSource::HandleMessage(int32 message, const void* data, size_t size)
{
	(void)message;
	(void)data;
	(void)size;
	return B_ERROR;
}


status_t
DeviceTimeSource::TimeSourceOp(const time_source_op_info& op, void* reserved)
{
	(void)op;
	(void)reserved;
	return B_OK;
}


void
DeviceTimeSource::HandleEvent(const media_timed_event* event,
	bigtime_t lateness, bool realTimeEvent)
{
	(void)event;
	(void)lateness;
	(void)realTimeEvent;
}


void*
DeviceTimeSource::Serve(void* self)
{
	static_cast<DeviceTimeSource*>(self)->ServeArea();
	return NULL;
}


void
DeviceTimeSource::ServeArea()
{
	char service[64];
	snprintf(service, sizeof(service), "timesource-%" B_PRId32, ID());
	int listenFd = service_listen_system(service);
	if (listenFd < 0) {
		fprintf(stderr, "media_presenter: timesource service failed\n");
		return;
	}
	char areaName[32];
	snprintf(areaName, sizeof(areaName), "__timesource_buf_%" B_PRId32, ID());
	area_id area = -1;
	for (int attempt = 0; attempt < 50 && area < 0; attempt++) {
		area = find_area(areaName);
		if (area < 0)
			snooze(20000);
	}
	if (area < 0) {
		fprintf(stderr, "media_presenter: no clock area %s\n", areaName);
		close(listenFd);
		return;
	}
	int memfd = kanso_area_fd(area);
	if (memfd < 0) {
		close(listenFd);
		return;
	}
	while (true) {
		int conn = accept(listenFd, NULL, NULL);
		if (conn < 0)
			continue;
		int pidfd = -1;
		if (service_peer_session(conn, &pidfd) != 0) {
			fprintf(stderr, "media_presenter: timesource peer refused\n");
			close(conn);
			continue;
		}
		if (pidfd >= 0)
			close(pidfd);
		uint32_t magic = kTimeSourceMagic;
		service_send_fds(conn, &magic, sizeof(magic), &memfd, 1);
		close(conn);
	}
}

}  // namespace media
}  // namespace kanso
