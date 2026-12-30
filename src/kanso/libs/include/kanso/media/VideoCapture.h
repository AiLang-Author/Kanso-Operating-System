/*
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT License.
 *
 * BVideoCapture: camera capture through the camera service.
 * Delivers RGB32 frames via callback. Reports the associated
 * PipeWire audio source so apps can pair video + mic with
 * BMediaRecorder.
 */
#ifndef _VIDEO_CAPTURE_H
#define _VIDEO_CAPTURE_H


#include <Bitmap.h>
#include <Locker.h>
#include <MediaDefs.h>
#include <ObjectList.h>


struct video_capture_mode {
	uint32		width;
	uint32		height;
	uint32		fps;
	char		fourcc[8];
};


struct video_capture_info {
	char		id[64];
	char		name[128];
	char		serial[64];
	BObjectList<video_capture_mode, true>	modes;

	video_capture_info() : modes(4) {
		id[0] = '\0';
		name[0] = '\0';
		serial[0] = '\0';
	}
};


struct video_capture_format {
	uint32		width;
	uint32		height;
	uint32		fps;
	color_space	pixelFormat;
};


class BVideoCapture {
public:
	typedef void		(*FrameHook)(void* cookie, BBitmap* frame,
							bigtime_t timestamp);

						BVideoCapture(const char* name);
	virtual				~BVideoCapture();

	status_t			InitCheck() const;

	static	status_t	ListSources(
							BObjectList<video_capture_info, true>& into);

	status_t			Open(const char* deviceId,
							uint32 width, uint32 height, uint32 fps);
	void				Close();
	bool				IsOpen() const;

	status_t			Start();
	status_t			Stop();
	bool				IsRunning() const;

	void				SetFrameHook(FrameHook hook, void* cookie);

	status_t			CurrentFrame(BBitmap* into,
							bigtime_t* timestamp = NULL);

	const video_capture_format&	Format() const;

	const char*			AudioSource() const;

private:
	static	status_t	_ReaderEntry(void* data);
			void		_ReaderLoop();

	static	void		_I420ToRGB32(const uint8* src, uint8* dst,
							uint32 width, uint32 height, uint32 stride);

	static	status_t	_FindAudioSource(const char* deviceId,
							char* outName, size_t nameSize);

			char		fName[64];
			status_t	fInitErr;

			int			fCameraFd;
			int			fMemfd;
			int			fEventfd;
			void*		fRingMap;
			size_t		fRingSize;

			video_capture_format	fFormat;

			thread_id	fReaderThread;
			volatile bool fRunning;

			FrameHook	fFrameHook;
			void*		fFrameCookie;

			BBitmap*	fCurrentFrame;
			bigtime_t	fCurrentTimestamp;
			BLocker		fFrameLock;

			char		fAudioSource[128];
};


#endif	// _VIDEO_CAPTURE_H
