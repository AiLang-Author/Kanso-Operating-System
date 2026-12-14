/*
 * Copyright 2026 Kanso. Distributed under the terms of the MIT license.
 */
#ifndef RESIZE_PARAMETERS_PANEL_H
#define RESIZE_PARAMETERS_PANEL_H


#include <Window.h>


class BButton;
class BWindow;
class SizeSlider;


class ResizeParametersPanel : public BWindow {
public:
								ResizeParametersPanel(BWindow* window,
									off_t offset, off_t current, off_t minimum,
									off_t maximum);
	virtual						~ResizeParametersPanel();

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

			status_t			Go(off_t* size);

private:
			BButton*			fOkButton;
			SizeSlider*			fSizeSlider;
			off_t				fMinimum;
			status_t			fReturnStatus;
			sem_id				fExitSemaphore;
			BWindow*			fParent;
};


#endif
