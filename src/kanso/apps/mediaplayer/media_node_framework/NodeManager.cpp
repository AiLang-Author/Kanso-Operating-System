/*
 * Copyright (c) 2000-2008, Ingo Weinhold <ingo_weinhold@gmx.de>,
 * Copyright (c) 2000-2008, Stephan Aßmus <superstippi@gmx.de>,
 * All Rights Reserved. Distributed under the terms of the MIT license.
 */


//! This class controls our media nodes and general playback


#include "NodeManager.h"

#include <stdio.h>
#include <string.h>

#include <Bitmap.h>
#include <OS.h>
#include <SoundPlayer.h>

#include "AudioSupplier.h"
#include "VideoSupplier.h"
#include "VideoTarget.h"


// debugging
//#define TRACE_NODE_MANAGER
#ifdef TRACE_NODE_MANAGER
#	define TRACE(x...)	printf(x)
#	define ERROR(x...)	fprintf(stderr, x)
#else
#	define TRACE(x...)
#	define ERROR(x...)	fprintf(stderr, x)
#endif

#define print_error(str, status) printf(str ", error: %s\n", strerror(status))


NodeManager::NodeManager()
	:
	PlaybackManager(),
	fPerformanceTimeBase(0),
	fStatus(B_NO_INIT),
	fVideoTarget(NULL),
	fAudioSupplier(NULL),
	fVideoSupplier(NULL),
	fVideoBounds(0, 0, -1, -1),
	fPeakListener(NULL),
	fSoundPlayer(NULL),
	fAudioFramesSent(0),
	fNoAudio(false),
	fVideoThread(-1),
	fVideoRunning(false),
	fVideoBitmap(NULL),
	fVideoColorSpace(B_NO_COLOR_SPACE)
{
}


NodeManager::~NodeManager()
{
	_StopNodes();
	_TearDownNodes();
}


status_t
NodeManager::Init(BRect videoBounds, float videoFrameRate,
	color_space preferredVideoFormat, float audioFrameRate,
	uint32 audioChannels, int32 loopingMode, bool loopingEnabled,
	float speed, uint32 enabledNodes, bool useOverlays)
{
	// init base class
	PlaybackManager::Init(videoFrameRate, true, loopingMode, loopingEnabled,
		speed);

	// get some objects from a derived class
	if (fVideoTarget == NULL)
		fVideoTarget = CreateVideoTarget();

	if (fVideoSupplier == NULL)
		fVideoSupplier = CreateVideoSupplier();

	if (fAudioSupplier == NULL)
		fAudioSupplier = CreateAudioSupplier();

	return FormatChanged(videoBounds, videoFrameRate, preferredVideoFormat,
		audioFrameRate, audioChannels, enabledNodes, useOverlays, true);
}


status_t
NodeManager::InitCheck()
{
	return fStatus;
}


void
NodeManager::SetPlayMode(int32 mode, bool continuePlaying)
{
	int64 nextFrame = NextFrame();
	PlaybackManager::SetPlayMode(mode, continuePlaying);

	if (fSoundPlayer) {
		bool playing = (mode == MODE_PLAYING_FORWARD
			|| mode == MODE_PLAYING_BACKWARD);
		if (playing) {
			fAudioFramesSent = uint64(double(nextFrame)
				* fSoundPlayer->Format().frame_rate / FramesPerSecond());
			fSoundPlayer->SetHasData(true);
			fSoundPlayer->Start();
		} else {
			fSoundPlayer->SetHasData(false);
		}
	}
}


status_t
NodeManager::CleanupNodes()
{
	_StopNodes();
	return _TearDownNodes(false);
}


status_t
NodeManager::FormatChanged(BRect videoBounds, float videoFrameRate,
	color_space preferredVideoFormat, float audioFrameRate,
	uint32 audioChannels, uint32 enabledNodes, bool useOverlays, bool force)
{
	TRACE("NodeManager::FormatChanged()\n");

	if (!force && videoBounds == VideoBounds()
		&& videoFrameRate == FramesPerSecond()) {
		TRACE("   -> reusing existing nodes\n");
		// TODO: if enabledNodes would indicate that audio or video
		// is no longer needed, or, worse yet, suddenly needed when
		// it wasn't before, then we should not return here!
		PlaybackManager::Init(videoFrameRate, false, LoopMode(),
			IsLoopingEnabled(), Speed(), MODE_PLAYING_PAUSED_FORWARD,
			CurrentFrame());
		return B_OK;
	}

	_StopNodes();
	_TearDownNodes();

	PlaybackManager::Init(videoFrameRate, true, LoopMode(), IsLoopingEnabled(),
		Speed(), MODE_PLAYING_PAUSED_FORWARD, CurrentFrame());

	SetVideoBounds(videoBounds);

	status_t ret = _SetUpNodes(preferredVideoFormat, enabledNodes,
		useOverlays, audioFrameRate, audioChannels);
	if (ret == B_OK)
		_StartNodes();
	else
		fprintf(stderr, "unable to setup nodes: %s\n", strerror(ret));

	return ret;
}


bigtime_t
NodeManager::RealTimeForTime(bigtime_t time) const
{
	return fPerformanceTimeBase + time;
}


bigtime_t
NodeManager::TimeForRealTime(bigtime_t time) const
{
	return time - fPerformanceTimeBase;
}


void
NodeManager::SetCurrentAudioTime(bigtime_t time)
{
//printf("NodeManager::SetCurrentAudioTime(%lld)\n", time);
	PlaybackManager::SetCurrentAudioTime(time);
	if (!fVideoBitmap) {
		PlaybackManager::SetCurrentVideoTime(time);
	}
}


void
NodeManager::SetVideoBounds(BRect bounds)
{
	if (bounds != fVideoBounds) {
		fVideoBounds = bounds;
		NotifyVideoBoundsChanged(fVideoBounds);
	}
}


BRect
NodeManager::VideoBounds() const
{
	return fVideoBounds;
}


void
NodeManager::SetVideoTarget(VideoTarget* videoTarget)
{
	if (videoTarget != fVideoTarget)
		fVideoTarget = videoTarget;
}


VideoTarget*
NodeManager::GetVideoTarget() const
{
	return fVideoTarget;
}


void
NodeManager::SetVolume(float percent)
{
	if (fSoundPlayer)
		fSoundPlayer->SetVolume(percent);
}


void
NodeManager::SetPeakListener(BHandler* handler)
{
	fPeakListener = handler;
}


// #pragma mark -


void
NodeManager::_SoundPlayerCallback(void* cookie, void* buffer, size_t size,
	const media_raw_audio_format& format)
{
	NodeManager* manager = static_cast<NodeManager*>(cookie);
	AudioSupplier* supplier = manager->fAudioSupplier;

	size_t sampleSize = format.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
	size_t numSamples = size / sampleSize;
	int64 frameCount = numSamples / format.channel_count;

	bigtime_t startTime = bigtime_t(double(manager->fAudioFramesSent)
		* 1000000.0 / format.frame_rate);
	bigtime_t endTime = bigtime_t(double(manager->fAudioFramesSent + frameCount)
		* 1000000.0 / format.frame_rate);

	status_t gfErr = B_ERROR;
	if (supplier == NULL) {
		gfErr = B_ERROR;
	} else if (supplier->InitCheck() != B_OK) {
		static int _icDbg = 0;
		if (_icDbg < 3) {
			fprintf(stderr, "CB: supplier InitCheck=%d\n",
				(int)supplier->InitCheck());
			_icDbg++;
		}
		gfErr = B_ERROR;
	} else {
		gfErr = supplier->GetFrames(buffer, frameCount, startTime, endTime);
	}
	if (gfErr != B_OK)
		memset(buffer, 0, size);

	static int _acDbg = 0;
	if (_acDbg < 5) {
		int64 dbgFrame = manager->FrameForTime(startTime);
		int32 dbgDir = 0;
		int64 dbgPF = manager->PlaylistFrameAtFrame(dbgFrame, dbgDir);
		fprintf(stderr, "CB: err=%d t=%lld-%lld frame=%lld dir=%d pf=%lld dur=%lld mode=%d\n",
			(int)gfErr, (long long)startTime, (long long)endTime,
			(long long)dbgFrame, (int)dbgDir, (long long)dbgPF,
			(long long)manager->Duration(), (int)manager->PlayMode());
		_acDbg++;
	}

	manager->fAudioFramesSent += frameCount;
}


int32
NodeManager::_VideoThreadEntry(void* cookie)
{
	static_cast<NodeManager*>(cookie)->_VideoLoop();
	return 0;
}


void
NodeManager::_VideoLoop()
{
	bigtime_t frameInterval = bigtime_t(1000000.0 / FramesPerSecond());
	int64 frameNumber = 0;

	while (fVideoRunning) {
		if (fVideoSupplier && fVideoBitmap && fVideoTarget) {
			media_raw_video_format vidFormat = {};
			vidFormat.display.format = fVideoColorSpace;
			vidFormat.display.line_width = uint32(fVideoBounds.IntegerWidth() + 1);
			vidFormat.display.line_count = uint32(fVideoBounds.IntegerHeight() + 1);
			vidFormat.display.bytes_per_row = fVideoBitmap->BytesPerRow();
			vidFormat.field_rate = FramesPerSecond();

			bool wasCached = false;
			status_t err = fVideoSupplier->FillBuffer(frameNumber,
				fVideoBitmap->Bits(), vidFormat, false, wasCached);
			if (err == B_OK) {
				fVideoTarget->SetBitmap(fVideoBitmap);
				int32 mode = PlayMode();
				if (mode == MODE_PLAYING_FORWARD
					|| mode == MODE_PLAYING_BACKWARD) {
					bigtime_t videoTime = bigtime_t(double(frameNumber)
						* 1000000.0 / FramesPerSecond());
					SetCurrentVideoTime(videoTime);
				}
			}
		}

		bigtime_t targetTime = fPerformanceTimeBase
			+ bigtime_t(double(frameNumber + 1) * 1000000.0 / FramesPerSecond());
		bigtime_t now = system_time();
		bigtime_t waitTime = targetTime - now;
		if (waitTime > 0 && waitTime < frameInterval * 2)
			snooze(waitTime);
		else if (waitTime < -frameInterval) {
			if (LockWithTimeout(10000) == B_OK) {
				FrameDropped();
				Unlock();
			}
		}
		frameNumber++;
	}
}


status_t
NodeManager::_SetUpNodes(color_space preferredVideoFormat, uint32 enabledNodes,
	bool useOverlays, float audioFrameRate, uint32 audioChannels)
{
	TRACE("NodeManager::_SetUpNodes()\n");
	fStatus = B_OK;

	// setup direct video rendering
	if (enabledNodes != AUDIO_ONLY) {
		fVideoColorSpace = preferredVideoFormat;
		if (fVideoColorSpace == B_NO_COLOR_SPACE)
			fVideoColorSpace = B_RGB32;
		delete fVideoBitmap;
		fVideoBitmap = new BBitmap(fVideoBounds, fVideoColorSpace);
		if (fVideoBitmap->InitCheck() != B_OK) {
			print_error("Can't create video bitmap", fVideoBitmap->InitCheck());
			delete fVideoBitmap;
			fVideoBitmap = NULL;
			return B_NO_MEMORY;
		}
	} else
		printf("running without video node\n");

	// setup audio via BSoundPlayer (no BMediaRoster needed)
	if (enabledNodes != VIDEO_ONLY) {
		fStatus = _SetUpAudioNodes(audioFrameRate, audioChannels);
		if (fStatus != B_OK) {
			print_error("Error setting up audio nodes", fStatus);
			return fStatus;
		}
		fNoAudio = false;
	} else {
		fNoAudio = true;
		printf("running without audio node\n");
	}

	return fStatus;
}


status_t
NodeManager::_SetUpAudioNodes(float audioFrameRate, uint32 audioChannels)
{
	media_raw_audio_format format;
	format.frame_rate = audioFrameRate;
	format.channel_count = audioChannels;
	format.format = media_raw_audio_format::B_AUDIO_FLOAT;
	format.byte_order = B_MEDIA_HOST_ENDIAN;
	format.buffer_size = 4096;

	fSoundPlayer = new BSoundPlayer(&format, "MediaPlayer",
		_SoundPlayerCallback, NULL, this);
	fStatus = fSoundPlayer->InitCheck();
	if (fStatus != B_OK) {
		print_error("unable to create BSoundPlayer", fStatus);
		delete fSoundPlayer;
		fSoundPlayer = NULL;
		return fStatus;
	}

	media_format mediaFormat;
	memset(&mediaFormat, 0, sizeof(mediaFormat));
	mediaFormat.type = B_MEDIA_RAW_AUDIO;
	static_cast<media_raw_audio_format&>(mediaFormat.u.raw_audio) =
		fSoundPlayer->Format();
	fAudioSupplier->SetFormat(mediaFormat);
	fAudioFramesSent = 0;

	return B_OK;
}


status_t
NodeManager::_TearDownNodes(bool disconnect)
{
	TRACE("NodeManager::_TearDownNodes()\n");

	if (fSoundPlayer) {
		delete fSoundPlayer;
		fSoundPlayer = NULL;
		fAudioFramesSent = 0;
	}

	delete fVideoBitmap;
	fVideoBitmap = NULL;

	TRACE("NodeManager::_TearDownNodes() done\n");
	return B_OK;
}


status_t
NodeManager::_StartNodes()
{
	status_t status = B_OK;

	fPerformanceTimeBase = system_time();

	if (fVideoBitmap && fVideoSupplier && fVideoTarget) {
		fVideoRunning = true;
		fVideoThread = spawn_thread(_VideoThreadEntry, "video renderer",
			B_DISPLAY_PRIORITY, this);
		if (fVideoThread >= 0)
			resume_thread(fVideoThread);
	}

	return status;
}


void
NodeManager::_StopNodes()
{
	TRACE("NodeManager::_StopNodes()\n");

	if (fSoundPlayer) {
		fSoundPlayer->Stop();
		fSoundPlayer->SetHasData(false);
	}

	if (fVideoRunning) {
		fVideoRunning = false;
		if (fVideoThread >= 0) {
			status_t dummy;
			wait_for_thread(fVideoThread, &dummy);
			fVideoThread = -1;
		}
	}
	if (fVideoTarget)
		fVideoTarget->SetBitmap(NULL);

	TRACE("NodeManager::_StopNodes() done\n");
}
