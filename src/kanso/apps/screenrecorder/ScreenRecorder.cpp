#include "MovieFile.h"

#include <Application.h>
#include <Bitmap.h>
#include <Button.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Screen.h>
#include <StringView.h>
#include <Window.h>

#include <OS.h>

#include <atomic>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
	kMsgRecord = 'rec ',
	kMsgTick = 'tick',
	kMsgShowStop = 'show',
	kMsgStop = 'stop',
	kMsgDone = 'done',
	kMsgPulse = 'puls'
};

class RecorderWindow;

struct RecordJob {
	char				path[1024];
	int					fps;
	BRect				skip;
	std::atomic<bool>*	stop;
	BMessenger			owner;
};

static void
PastePlate(BBitmap* bits, const BRect& rect, const uint8_t* plate,
	int plateStride)
{
	if (plate == NULL || !rect.IsValid())
		return;
	uint8_t* dest = (uint8_t*)bits->Bits();
	int stride = bits->BytesPerRow();
	int width = rect.IntegerWidth() + 1;
	int height = rect.IntegerHeight() + 1;
	int x0 = (int)rect.left;
	int y0 = (int)rect.top;
	for (int y = 0; y < height; y++) {
		memcpy(dest + (y0 + y) * stride + x0 * 4,
			plate + y * plateStride, (size_t)width * 4);
	}
}

static int32
RecordThread(void* data)
{
	RecordJob* job = (RecordJob*)data;
	BMessage done(kMsgDone);
	done.AddString("path", job->path);
	// The recorder window has just hidden. Give the screen a moment to
	// drop it before the first frame.
	snooze(200000);

	BScreen screen;
	BBitmap* bits = NULL;
	if (screen.GetBitmap(&bits, false) != B_OK || bits == NULL) {
		done.AddInt32("frames", 0);
		done.AddString("error", "The screen could not be read.");
		job->owner.SendMessage(&done);
		delete job;
		return 0;
	}
	color_space space = bits->ColorSpace();
	if (space != B_RGB32 && space != B_RGBA32) {
		delete bits;
		done.AddInt32("frames", 0);
		done.AddString("error", "The screen is not a 32-bit picture.");
		job->owner.SendMessage(&done);
		delete job;
		return 0;
	}

	int width = bits->Bounds().IntegerWidth() + 1;
	int height = bits->Bounds().IntegerHeight() + 1;
	if ((width & 1) != 0)
		width--;
	if ((height & 1) != 0)
		height--;

	BRect screenFrame = screen.Frame();
	BRect skip = job->skip.OffsetByCopy(-screenFrame.left, -screenFrame.top);
	skip = skip & BRect(0, 0, width - 1, height - 1);
	uint8_t* plate = NULL;
	int plateStride = 0;
	if (skip.IsValid()) {
		plateStride = (skip.IntegerWidth() + 1) * 4;
		int plateBytes = plateStride * (skip.IntegerHeight() + 1);
		plate = new (std::nothrow) uint8_t[plateBytes];
		if (plate != NULL) {
			uint8_t* src = (uint8_t*)bits->Bits();
			int stride = bits->BytesPerRow();
			for (int y = 0; y <= skip.IntegerHeight(); y++) {
				memcpy(plate + y * plateStride,
					src + ((int)skip.top + y) * stride
						+ (int)skip.left * 4,
					(size_t)plateStride);
			}
		}
	}

	MovieFile movie;
	if (movie.Open(job->path, width, height, job->fps) != 0) {
		delete bits;
		delete[] plate;
		done.AddInt32("frames", 0);
		done.AddString("error", movie.Error());
		job->owner.SendMessage(&done);
		delete job;
		return 0;
	}

	job->owner.SendMessage(kMsgShowStop);
	bigtime_t period = 1000000 / job->fps;
	bigtime_t origin = system_time();
	int written = 0;
	int grabs = 0;
	int lastPulse = -1;
	int loops = 0;
	char note[160];
	note[0] = '\0';
	while (!job->stop->load()) {
		grabs++;
		bigtime_t mark = system_time();
		PastePlate(bits, skip, plate, plateStride);
		if (movie.WriteFrame((const uint8_t*)bits->Bits(),
				bits->BytesPerRow()) != 0) {
			snprintf(note, sizeof(note), "%s", movie.Error());
			break;
		}
		bigtime_t wrote = system_time();
		written++;
		bigtime_t now = wrote;
		int want = (int)((now - origin) / period) + 1;
		// A long stall must not be papered over with hundreds of copies
		// before the next grab. Fill at most two frame-times, then grab
		// again. Close still keeps a constant rate for the frames written.
		int fill = want - written;
		if (fill > 2)
			fill = 2;
		bool holdFailed = false;
		for (int n = 0; n < fill && !job->stop->load(); n++) {
			if (movie.RepeatLast() != 0) {
				holdFailed = true;
				break;
			}
			written++;
		}
		bigtime_t held = system_time();
		if (holdFailed) {
			snprintf(note, sizeof(note), "%s", movie.Error());
			break;
		}
		if (loops < 8 || (loops % 30) == 0) {
			fprintf(stderr,
				"loop %d write %lld us hold %lld us want %d written %d\n",
				loops, (long long)(wrote - mark), (long long)(held - wrote),
				want, written);
		}
		now = system_time();
		int second = (int)((now - origin) / 1000000);
		if (second != lastPulse) {
			lastPulse = second;
			BMessage pulse(kMsgPulse);
			pulse.AddInt32("seconds", second);
			pulse.AddInt32("grabs", grabs);
			job->owner.SendMessage(&pulse);
		}
		bigtime_t nextAt = origin + (bigtime_t)written * period;
		now = system_time();
		if (now < nextAt)
			snooze(nextAt - now);
		if (job->stop->load())
			break;
		bigtime_t beforeRead = system_time();
		if (screen.ReadBitmap(bits, false) != B_OK)
			break;
		if (loops < 8 || (loops % 30) == 0) {
			fprintf(stderr, "loop %d read %lld us\n", loops,
				(long long)(system_time() - beforeRead));
		}
		loops++;
	}
	done.AddInt32("grabs", grabs);
	done.AddInt32("seconds",
		(int32)((system_time() - origin) / 1000000));

	int frames = movie.Frames();
	const char* error = NULL;
	char errorCopy[160];
	errorCopy[0] = '\0';
	if (movie.Close() != 0) {
		snprintf(errorCopy, sizeof(errorCopy), "%s", movie.Error());
		error = errorCopy;
		unlink(job->path);
		frames = 0;
	} else if (note[0] != '\0')
		done.AddString("note", note);
	delete bits;
	delete[] plate;
	done.AddInt32("frames", frames);
	if (error != NULL)
		done.AddString("error", error);
	job->owner.SendMessage(&done);
	delete job;
	return 0;
}

class StopWindow : public BWindow {
public:
	StopWindow(BRect frame, const BMessenger& owner)
		:
		BWindow(frame, "Stop", B_NO_BORDER_WINDOW_LOOK,
			B_FLOATING_ALL_WINDOW_FEEL,
			B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE
				| B_NOT_MINIMIZABLE | B_AVOID_FOCUS
				| B_WILL_ACCEPT_FIRST_CLICK | B_NOT_CLOSABLE
				| B_SAME_POSITION_IN_ALL_WORKSPACES),
		fButton(NULL)
	{
		// The label grows to "Stop   0:00:00   30 fps". The frame is
		// fixed before the clean plate is taken, so the text can change.
		fButton = new BButton(Bounds(), "stop", "Stop   0:00:00",
			new BMessage(kMsgStop));
		fButton->SetTarget(owner);
		AddChild(fButton);
		SetWorkspaces(B_ALL_WORKSPACES);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != kMsgPulse) {
			BWindow::MessageReceived(message);
			return;
		}
		int32 seconds = 0;
		int32 grabs = 0;
		message->FindInt32("seconds", &seconds);
		message->FindInt32("grabs", &grabs);
		if (seconds < 0)
			seconds = 0;
		int fps = seconds > 0 ? (int)(grabs / seconds) : 0;
		int hours = (int)(seconds / 3600);
		int mins = (int)((seconds % 3600) / 60);
		int secs = (int)(seconds % 60);
		char label[64];
		if (fps > 0) {
			snprintf(label, sizeof(label), "Stop   %d:%02d:%02d   %d fps",
				hours, mins, secs, fps);
		} else {
			snprintf(label, sizeof(label), "Stop   %d:%02d:%02d",
				hours, mins, secs);
		}
		fButton->SetLabel(label);
	}

private:
	BButton*			fButton;
};

class RecorderWindow : public BWindow {
public:
	RecorderWindow()
		:
		BWindow(BRect(80, 80, 520, 280), "Screen Recorder",
			B_TITLED_WINDOW,
			B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_ZOOMABLE | B_NOT_RESIZABLE),
		fRecord(NULL),
		fStatus(NULL),
		fRates(NULL),
		fRunner(NULL),
		fStopWindow(NULL),
		fStop(false),
		fRecording(false),
		fQuitAfter(false),
		fLeft(0),
		fThread(-1),
		fFps(30)
	{
		BPopUpMenu* rates = new BPopUpMenu("30");
		rates->SetRadioMode(true);
		const int choices[] = { 24, 30 };
		for (size_t i = 0; i < sizeof(choices) / sizeof(choices[0]); i++) {
			char label[8];
			snprintf(label, sizeof(label), "%d", choices[i]);
			BMenuItem* item = new BMenuItem(label, NULL);
			rates->AddItem(item);
			if (choices[i] == 30)
				item->SetMarked(true);
		}
		fRates = new BMenuField("fps", "Frames per second:", rates);
		fStatus = new BStringView("status", "Ready.");
		fRecord = new BButton("record", "Record", new BMessage(kMsgRecord));
		BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(new BStringView("",
				"Records the screen to a Motion JPEG movie on the Desktop."))
			.Add(new BStringView("",
				"It keeps going until you click Stop. There is no time limit."))
			.Add(new BStringView("",
				"Recording starts three seconds after Record, so you can switch windows."))
			.Add(new BStringView("",
				"The corner Stop button shows the elapsed time and is left out of the movie."))
			.Add(fRates)
			.Add(fStatus)
			.Add(fRecord);
		fRecord->MakeDefault(true);
		ResizeToPreferred();
		Show();
	}

	void Stop()
	{
		fStop.store(true);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgRecord:
				StartCountdown();
				break;
			case kMsgTick:
				Tick();
				break;
			case kMsgShowStop:
				if (fStopWindow != NULL && fStopWindow->IsHidden())
					fStopWindow->Show();
				break;
			case kMsgPulse:
				if (fStopWindow != NULL)
					fStopWindow->PostMessage(message);
				break;
			case kMsgStop:
				Stop();
				break;
			case kMsgDone:
				Finished(message);
				break;
			default:
				BWindow::MessageReceived(message);
				break;
		}
	}

	virtual bool QuitRequested()
	{
		if (fRecording && fThread >= 0) {
			fQuitAfter = true;
			Stop();
			return false;
		}
		delete fRunner;
		fRunner = NULL;
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

private:
	void StartCountdown()
	{
		if (fRecording)
			return;
		fStop.store(false);
		BMenuItem* marked = fRates->Menu()->FindMarked();
		fFps = marked == NULL ? 30 : atoi(marked->Label());
		if (fFps < 1)
			fFps = 30;
		fRecording = true;
		fQuitAfter = false;
		fLeft = 3;
		fRecord->SetEnabled(false);
		fRates->SetEnabled(false);
		fStatus->SetText(
			"Starting in 3. Switch to the window you want to show.");
		delete fRunner;
		BMessage tick(kMsgTick);
		fRunner = new BMessageRunner(BMessenger(this), &tick, 1000000, 3);
	}

	void Tick()
	{
		if (!fRecording)
			return;
		if (fStop.load()) {
			delete fRunner;
			fRunner = NULL;
			fRecording = false;
			fRecord->SetEnabled(true);
			fRates->SetEnabled(true);
			fStatus->SetText("Recording cancelled.");
			return;
		}
		fLeft--;
		if (fLeft > 0) {
			char text[80];
			snprintf(text, sizeof(text),
				"Starting in %d. Switch to the window you want to show.",
				fLeft);
			fStatus->SetText(text);
			return;
		}
		delete fRunner;
		fRunner = NULL;
		Begin();
	}

	void Begin()
	{
		BPath desktop;
		if (find_directory(B_DESKTOP_DIRECTORY, &desktop) != B_OK) {
			Fail("The Desktop folder could not be found.");
			return;
		}
		time_t now = time(NULL);
		struct tm local;
		localtime_r(&now, &local);
		char name[64];
		snprintf(name, sizeof(name),
			"Screencast-%04d%02d%02d-%02d%02d%02d.avi",
			local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
			local.tm_hour, local.tm_min, local.tm_sec);
		BPath path;
		path.SetTo(desktop.Path(), name);

		BScreen screen;
		BRect frame = screen.Frame();
		// Wide enough for "Stop   0:00:00   30 fps" and never resized,
		// so the clean plate taken on the first frame still covers it.
		BRect stopFrame(frame.right - 308, frame.top + 8,
			frame.right - 8, frame.top + 40);
		fStopWindow = new StopWindow(stopFrame, BMessenger(this));
		fStop.store(false);

		RecordJob* job = new RecordJob();
		snprintf(job->path, sizeof(job->path), "%s", path.Path());
		job->fps = fFps;
		job->skip = stopFrame;
		job->stop = &fStop;
		job->owner = BMessenger(this);
		fThread = spawn_thread(RecordThread, "screen record",
			B_DISPLAY_PRIORITY, job);
		if (fThread < 0) {
			delete job;
			Fail("The recording thread could not be started.");
			return;
		}
		fStatus->SetText("Recording until you click Stop.");
		Hide();
		resume_thread(fThread);
	}

	void Fail(const char* text)
	{
		fRecording = false;
		fRecord->SetEnabled(true);
		fRates->SetEnabled(true);
		fStatus->SetText(text);
		CloseStopWindow();
		if (IsHidden())
			Show();
		if (fQuitAfter)
			be_app->PostMessage(B_QUIT_REQUESTED);
	}

	void CloseStopWindow()
	{
		if (fStopWindow == NULL)
			return;
		StopWindow* window = fStopWindow;
		fStopWindow = NULL;
		window->Quit();
	}

	void Finished(BMessage* message)
	{
		fThread = -1;
		fRecording = false;
		CloseStopWindow();
		const char* error = NULL;
		message->FindString("error", &error);
		int32 frames = 0;
		message->FindInt32("frames", &frames);
		const char* path = NULL;
		message->FindString("path", &path);
		const char* note = NULL;
		message->FindString("note", &note);
		int32 grabs = 0;
		int32 seconds = 0;
		message->FindInt32("grabs", &grabs);
		message->FindInt32("seconds", &seconds);
		if (error != NULL && error[0] != '\0')
			fStatus->SetText(error);
		else if (path != NULL) {
			char text[1200];
			int rate = seconds > 0 ? (int)(grabs / seconds) : 0;
			if (note != NULL && note[0] != '\0') {
				snprintf(text, sizeof(text),
					"Saved %s (%d frames, captured %d fps). %s",
					path, (int)frames, rate, note);
			} else if (rate > 0) {
				snprintf(text, sizeof(text),
					"Saved %s (%d frames, captured %d fps).",
					path, (int)frames, rate);
			} else {
				snprintf(text, sizeof(text), "Saved %s (%d frames).",
					path, (int)frames);
			}
			fStatus->SetText(text);
		} else
			fStatus->SetText("Recording finished.");
		fRecord->SetEnabled(true);
		fRates->SetEnabled(true);
		if (fQuitAfter) {
			be_app->PostMessage(B_QUIT_REQUESTED);
			return;
		}
		if (IsHidden())
			Show();
		Activate(true);
	}

	BButton*			fRecord;
	BStringView*		fStatus;
	BMenuField*			fRates;
	BMessageRunner*		fRunner;
	StopWindow*			fStopWindow;
	std::atomic<bool>	fStop;
	bool				fRecording;
	bool				fQuitAfter;
	int					fLeft;
	thread_id			fThread;
	int					fFps;
};

class RecorderApp : public BApplication {
public:
	RecorderApp()
		:
		BApplication("application/x-vnd.Kanso-ScreenRecorder"),
		fWindow(new RecorderWindow())
	{
	}

	virtual void ArgvReceived(int32 argc, char** argv)
	{
		(void)argc;
		(void)argv;
		if (fWindow != NULL)
			fWindow->PostMessage(kMsgStop);
	}

private:
	RecorderWindow*		fWindow;
};

int
main()
{
	RecorderApp app;
	app.Run();
	return 0;
}
