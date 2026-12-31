#ifndef FAKE_CAMERA_H
#define FAKE_CAMERA_H


#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <thread>

#include <RingFormat.h>
#include <ServiceFd.h>


// Stands in for the camera service. Answers one OPEN with a ring that already
// holds one grey picture.
class FakeCamera {
public:
	// Without a picture the ring is too short to be read.
	FakeCamera(uint32_t width, uint32_t height, bool picture = true)
		:
		fListen(kanso::media::service_listen_system("media_camera"))
	{
		if (fListen >= 0)
			fThread = std::thread([=] { _Serve(width, height, picture); });
	}

	~FakeCamera()
	{
		if (fListen < 0)
			return;
		shutdown(fListen, SHUT_RDWR);
		fThread.join();
		close(fListen);
	}

	bool IsListening() const
	{
		return fListen >= 0;
	}

private:
	void _Serve(uint32_t width, uint32_t height, bool picture)
	{
		int client = accept(fListen, NULL, NULL);
		if (client < 0)
			return;
		char line[256];
		if (recv(client, line, sizeof(line), 0) > 0) {
			using namespace kanso::camera;
			uint32_t slotBytes = width * height * 3 / 2;
			size_t size = sizeof(CameraRingHeader)
				+ (picture ? slotBytes * kRingSlots : 0);
			int fds[2] = { memfd_create("test camera", MFD_CLOEXEC),
				eventfd(1, EFD_CLOEXEC | EFD_NONBLOCK) };
			CameraRingHeader header = {};
			header.magic = kRingMagic;
			header.width = width;
			header.height = height;
			header.stride = width;
			header.format = kRingFormatI420;
			header.slot_count = kRingSlots;
			header.slot_bytes = slotBytes;
			header.write_index = 1;
			header.mono_ns[0] = 1000000;
			if (ftruncate(fds[0], size) == 0
				&& pwrite(fds[0], &header, sizeof(header), 0)
					== sizeof(header)) {
				int length = snprintf(line, sizeof(line), "OK %u %u 30 %u\n",
					width, height, kRingSlots);
				kanso::media::service_send_fds(client, line, length, fds, 2);
			}
			close(fds[0]);
			close(fds[1]);
			// Until the capture closes.
			while (recv(client, line, sizeof(line), 0) > 0)
				;
		}
		close(client);
	}

	int			fListen;
	std::thread	fThread;
};


#endif	// FAKE_CAMERA_H
