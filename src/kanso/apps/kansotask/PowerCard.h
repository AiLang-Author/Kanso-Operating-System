/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_POWER_CARD_H
#define KANSO_TASK_POWER_CARD_H

#include "PowerProfiles.h"
#include "Widgets.h"

#include <Button.h>
#include <CheckBox.h>
#include <StringView.h>

#include <vector>

// Sent to the window with a "request" string for the power service.
const uint32 MSG_SET_POWER = 'pSET';

// The power profile buttons and the deep idle switch.
class PowerCard : public CardFrameView {
public:
	PowerCard();

	void SetPalette(const ThemePalette* palette);
	void SetState(const PowerState& state, double currentMHz);

	void AttachedToWindow() override;
	void MessageReceived(BMessage* msg) override;

private:
	const ThemePalette* fPalette = nullptr;
	BButton* fButtons[3] = {};
	bool fChosen[3] = {};
	BCheckBox* fDeepCheck = nullptr;
	BStringView* fDeepLabel = nullptr;
	BStringView* fNote = nullptr;
	BStringView* fStatus = nullptr;
};

#endif // KANSO_TASK_POWER_CARD_H
