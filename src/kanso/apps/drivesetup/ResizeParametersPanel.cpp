/*
 * Copyright 2026 Kanso. Distributed under the terms of the MIT license.
 */


#include "ResizeParametersPanel.h"

#include <stdio.h>

#include <Button.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <String.h>

#include "Support.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ResizeParametersPanel"


static const uint32 kMsgOk = 'ok__';
static const uint32 kMegaByte = 0x100000;


ResizeParametersPanel::ResizeParametersPanel(BWindow* window, off_t offset,
	off_t current, off_t minimum, off_t maximum)
	:
	BWindow(BRect(300, 200, 640, 320), B_TRANSLATE("Resize partition"),
		B_MODAL_WINDOW_LOOK, B_MODAL_SUBSET_WINDOW_FEEL,
		B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
	fOkButton(new BButton(B_TRANSLATE("Resize"), new BMessage(kMsgOk))),
	fMinimum(minimum),
	fReturnStatus(B_CANCELED),
	fExitSemaphore(create_sem(0, "resize panel exit")),
	fParent(window)
{
	AddToSubset(window);
	off_t span = maximum - minimum;
	if (span < kMegaByte)
		span = kMegaByte;
	fSizeSlider = new SizeSlider("size", B_TRANSLATE("Partition size"), NULL,
		offset, span, kMegaByte, minimum);
	off_t shown = current - minimum;
	if (shown < 0)
		shown = 0;
	if (shown > span)
		shown = span;
	fSizeSlider->SetSize(shown);

	char minLabel[64];
	char maxLabel[64];
	char buffer[64];
	snprintf(minLabel, sizeof(minLabel), "%s",
		string_for_size(minimum, buffer, sizeof(buffer)));
	snprintf(maxLabel, sizeof(maxLabel), "%s",
		string_for_size(maximum, buffer, sizeof(buffer)));
	fSizeSlider->SetLimitLabels(minLabel, maxLabel);

	BLayoutBuilder::Group<>(this, B_VERTICAL)
		.Add(fSizeSlider)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(new BButton(B_TRANSLATE("Cancel"), new BMessage(B_CANCEL)))
			.Add(fOkButton)
		.End()
		.SetInsets(B_USE_DEFAULT_SPACING);
	SetDefaultButton(fOkButton);
}


ResizeParametersPanel::~ResizeParametersPanel()
{
	delete_sem(fExitSemaphore);
	if (fOkButton->Window() == NULL)
		delete fOkButton;
}


bool
ResizeParametersPanel::QuitRequested()
{
	fReturnStatus = B_CANCELED;
	release_sem(fExitSemaphore);
	return false;
}


void
ResizeParametersPanel::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_CANCEL:
			fReturnStatus = B_CANCELED;
			release_sem(fExitSemaphore);
			break;
		case kMsgOk:
			fReturnStatus = B_OK;
			release_sem(fExitSemaphore);
			break;
		default:
			BWindow::MessageReceived(message);
			break;
	}
}


status_t
ResizeParametersPanel::Go(off_t* size)
{
	if (size == NULL)
		return B_BAD_VALUE;
	Hide();
	Show();
	if (!Lock())
		return B_CANCELED;
	if (fParent != NULL)
		CenterIn(fParent->Frame());
	Show();
	Unlock();

	while (true) {
		status_t status = acquire_sem_etc(fExitSemaphore, 1,
			B_CAN_INTERRUPT | B_RELATIVE_TIMEOUT, 50000);
		if (status != B_TIMED_OUT && status != B_INTERRUPTED)
			break;
		if (fParent != NULL)
			fParent->UpdateIfNeeded();
	}

	if (fReturnStatus == B_OK)
		*size = fMinimum + fSizeSlider->Size();
	status_t status = fReturnStatus;
	Quit();
	return status;
}
