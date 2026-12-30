/*
 * Copyright 2005, Jérôme Duval. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Inspired by SoundCapture from Be newsletter (Media Kit Basics: Consumers and Producers)
 */

#include "RecorderApp.h"
#include "RecorderWindow.h"


RecorderApp::RecorderApp(const char* signature)
	: BApplication(signature), fRecorderWin(NULL)
{
	fRecorderWin = new RecorderWindow();
}


RecorderApp::~RecorderApp()
{
}


status_t
RecorderApp::InitCheck()
{
	if (fRecorderWin)
		return fRecorderWin->InitCheck();
	return B_OK;
}


void
RecorderApp::ReadyToRun()
{
	if (fRecorderWin != NULL && fRecorderWin->InitCheck() != B_OK) {
		// Start the window thread before the alert, so quit does not
		// delete a looper that has never run.
		fRecorderWin->Show();
		fRecorderWin->ShowInitError();
	}
}


int
main()
{
	RecorderApp app("application/x-vnd.Kanso-MediaRecorder");
	app.Run();
	return 0;
}
