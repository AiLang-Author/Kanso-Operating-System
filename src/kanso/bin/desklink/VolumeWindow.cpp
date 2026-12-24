/*
 * Copyright 2003-2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT license.
 *
 * Authors:
 *		Jérôme Duval
 *		François Revol
 *		Axel Dörfler, axeld@pinc-software.de.
 *		John Scipione, jscipione@gmail.com
 */


#include <KansoSessionPaths.h>
#include "VolumeWindow.h"

#include "AudioRoute.h"

#include <Box.h>
#include <GroupLayout.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <Screen.h>
#include <Slider.h>

#include <stdio.h>
#include <string.h>

#include "VolumeControl.h"


static const uint32 kMsgOutputVolume = 'outv';
static const uint32 kMsgReloadOutputs = 'rout';


namespace {

void
write_file(const char* path, const char* text)
{
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.kanso-new", path);
	FILE* file = fopen(tmp, "w");
	if (file == NULL)
		return;
	fputs(text, file);
	if (fclose(file) != 0 || rename(tmp, path) != 0)
		unlink(tmp);
}

void
read_whole(const char* path, char* out, size_t size)
{
	out[0] = '\0';
	if (size == 0)
		return;
	FILE* file = fopen(path, "r");
	if (file == NULL)
		return;
	size_t n = fread(out, 1, size - 1, file);
	out[n] = '\0';
	fclose(file);
}

}  // namespace


VolumeWindow::VolumeWindow(BRect frame)
	:
	BWindow(frame, "VolumeWindow", B_BORDERED_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
		B_ASYNCHRONOUS_CONTROLS | B_WILL_ACCEPT_FIRST_CLICK | B_AUTO_UPDATE_SIZE_LIMITS, 0),
	fPanel(NULL),
	fVolumeSlider(NULL),
	fOutCount(0),
	fLoading(false),
	fRunner(NULL),
	fUpdatedCount(0)
{
	memset(fOutSlider, 0, sizeof(fOutSlider));
	memset(fShown, 0, sizeof(fShown));
	SetLayout(new BGroupLayout(B_VERTICAL));

	BGroupLayout* layout = new BGroupLayout(B_VERTICAL);
	layout->SetInsets(5, 5, 5, 5);
	layout->SetSpacing(4);

	fPanel = new BBox("sliderbox");
	fPanel->SetLayout(layout);
	fPanel->SetBorder(B_PLAIN_BORDER);
	AddChild(fPanel);

	fVolumeSlider = new VolumeControl();
	fVolumeSlider->SetModificationMessage(new BMessage(kMsgVolumeUpdate));
	fPanel->AddChild(fVolumeSlider);
	fVolumeSlider->SetTarget(this);
	LoadOutputs();
	Fit();
}


VolumeWindow::~VolumeWindow()
{
	delete fRunner;
}


void
VolumeWindow::Show()
{
	if (fRunner == NULL) {
		BMessage reload(kMsgReloadOutputs);
		fRunner = new BMessageRunner(BMessenger(this), &reload, 1000000);
	}
	BWindow::Show();
}


void
VolumeWindow::WriteOutputVolume(const char* id, int percent)
{
	char existing[16384];
	read_whole(kanso_session::AudioFile("volumes").c_str(), existing, sizeof(existing));
	char next[16384];
	if (kanso::media::route_upsert_volume(existing, id, percent, next,
		sizeof(next)) < 0)
		return;
	write_file(kanso_session::AudioFile("volumes").c_str(), next);
}


void
VolumeWindow::LoadOutputs()
{
	char text[65536];
	read_whole(kanso_session::AudioFile("outputs").c_str(), text, sizeof(text));
	kanso::media::RouteCatalog catalog;
	if (kanso::media::route_read_catalog(text, &catalog) < 0)
		memset(&catalog, 0, sizeof(catalog));
	char volumes[16384];
	read_whole(kanso_session::AudioFile("volumes").c_str(), volumes, sizeof(volumes));
	kanso::media::RouteVolume items[64];
	int itemCount = kanso::media::route_read_volumes(volumes, items, 64);
	if (itemCount < 0)
		itemCount = 0;

	char nextIds[64][96];
	int nextCount = 0;
	for (int i = 0; i < catalog.count && nextCount < 64; i++) {
		snprintf(nextIds[nextCount], sizeof(nextIds[nextCount]), "%s",
			catalog.outputs[i].id);
		nextCount++;
	}
	bool same = nextCount == fOutCount;
	if (same) {
		for (int i = 0; i < nextCount; i++) {
			if (strcmp(nextIds[i], fOutId[i]) != 0)
				same = false;
		}
	}
	if (same) {
		fLoading = true;
		for (int i = 0; i < fOutCount; i++) {
			if (fOutSlider[i] == NULL)
				continue;
			int percent = 80;
			for (int v = 0; v < itemCount; v++) {
				if (strcmp(items[v].id, fOutId[i]) == 0)
					percent = items[v].percent;
			}
			if (fOutSlider[i]->Value() == fShown[i] && fShown[i] != percent) {
				fOutSlider[i]->SetValue(percent);
				fShown[i] = percent;
			}
		}
		fLoading = false;
		return;
	}

	for (int i = 0; i < fOutCount; i++) {
		if (fOutSlider[i] == NULL)
			continue;
		fOutSlider[i]->RemoveSelf();
		delete fOutSlider[i];
		fOutSlider[i] = NULL;
	}
	fOutCount = nextCount;
	fLoading = true;
	for (int i = 0; i < fOutCount; i++) {
		snprintf(fOutId[i], sizeof(fOutId[i]), "%s", nextIds[i]);
		BMessage* message = new BMessage(kMsgOutputVolume);
		message->AddString("id", fOutId[i]);
		const char* label = catalog.outputs[i].name[0] != '\0'
			? catalog.outputs[i].name : fOutId[i];
		fOutSlider[i] = new BSlider(label, label, message, 0, 100,
			B_HORIZONTAL);
		int percent = 80;
		for (int v = 0; v < itemCount; v++) {
			if (strcmp(items[v].id, fOutId[i]) == 0)
				percent = items[v].percent;
		}
		fOutSlider[i]->SetValue(percent);
		fShown[i] = percent;
		fOutSlider[i]->SetTarget(this);
		fPanel->AddChild(fOutSlider[i]);
	}
	fLoading = false;
}


void
VolumeWindow::Fit()
{
	float height = 72.0f + 46.0f * fOutCount;
	if (height < 88)
		height = 88;
	BRect screenFrame(BScreen(B_MAIN_SCREEN_ID).Frame());
	if (height > screenFrame.Height() - 16)
		height = screenFrame.Height() - 16;
	ResizeTo(340, height);

	const int32 kMargin = 3;
	BRect windowRect = Frame();
	if (screenFrame.right < windowRect.right + kMargin)
		MoveBy(- kMargin - windowRect.right + screenFrame.right, 0);
	if (screenFrame.bottom < windowRect.bottom + kMargin)
		MoveBy(0, - kMargin - windowRect.bottom + screenFrame.bottom);
	if (screenFrame.left > windowRect.left - kMargin)
		MoveBy(kMargin + screenFrame.left - windowRect.left, 0);
	if (screenFrame.top > windowRect.top - kMargin)
		MoveBy(0, kMargin + screenFrame.top - windowRect.top);
}


void
VolumeWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgOutputVolume: {
			if (fLoading)
				break;
			const char* id = NULL;
			if (message->FindString("id", &id) != B_OK || id == NULL)
				break;
			for (int i = 0; i < fOutCount; i++) {
				if (strcmp(fOutId[i], id) != 0 || fOutSlider[i] == NULL)
					continue;
				int percent = fOutSlider[i]->Value();
				WriteOutputVolume(id, percent);
				fShown[i] = percent;
				break;
			}
			break;
		}

		case kMsgReloadOutputs: {
			int before = fOutCount;
			LoadOutputs();
			if (fOutCount != before)
				Fit();
			break;
		}

		case kMsgVolumeUpdate:
			fUpdatedCount++;
			break;

		case kMsgVolumeChanged:
			if (fUpdatedCount < 2) {
				// If the slider was set by click only, wait a bit until
				// closing the window to give some feedback that how volume
				// was changed, and that it is.
				BMessage quit(B_QUIT_REQUESTED);
				BMessageRunner::StartSending(this, &quit, 150000, 1);
			} else
				Quit();
			break;

		case B_QUIT_REQUESTED:
			Quit();
			break;

		default:
			BWindow::MessageReceived(message);
			break;
	}
}

