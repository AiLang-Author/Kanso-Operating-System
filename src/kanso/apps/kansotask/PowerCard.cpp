/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "PowerCard.h"

#include <LayoutBuilder.h>
#include <Window.h>

#include <cstdio>

namespace {

const uint32 MSG_PROFILE = 'pPRF';
const uint32 MSG_DEEP = 'pDEP';

struct Profile {
	const char* id;
	const char* label;
	const char* note;
};

const Profile kProfiles[] = {
	{"low", "Low power",
		"Keeps the processor at its lower speeds. Cooler and quieter."},
	{"balanced", "Balanced",
		"Runs fast when there is work and slows down when there is none."},
	{"performance", "Performance",
		"Keeps the processor at full speed. Uses the most power."},
};

} // namespace

PowerCard::PowerCard()
	:
	CardFrameView("power_card", "Power profile")
{
	for (int i = 0; i < 3; ++i) {
		auto* msg = new BMessage(MSG_PROFILE);
		msg->AddInt32("index", i);
		fButtons[i] = new BButton(kProfiles[i].id, kProfiles[i].label, msg);
		fButtons[i]->SetBehavior(BButton::B_TOGGLE_BEHAVIOR);
		fButtons[i]->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	}
	fNote = new BStringView("power_note", "");
	fDeepCheck = new BCheckBox("deep_idle", nullptr, new BMessage(MSG_DEEP));
	fDeepLabel = new BStringView("deep_idle_label",
		"Deep idle states: save power between tasks. Off answers a little faster.");
	fStatus = new BStringView("power_status", "");
	for (auto* label : {fNote, fDeepLabel, fStatus}) {
		label->SetExplicitMinSize(BSize(100, B_SIZE_UNSET));
		label->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		label->SetTruncation(B_TRUNCATE_END);
	}

	BLayoutBuilder::Group<>(this, B_VERTICAL, 6)
		.SetInsets(12, 30, 12, 10)
		.AddGroup(B_HORIZONTAL, 6)
			.Add(fButtons[0])
			.Add(fButtons[1])
			.Add(fButtons[2])
		.End()
		.Add(fNote)
		.AddGroup(B_HORIZONTAL, 4)
			.Add(fDeepCheck, 0.0f)
			.Add(fDeepLabel, 1.0f)
		.End()
		.Add(fStatus)
		.End();
	SetState(PowerState(), 0.0);
}

void PowerCard::AttachedToWindow()
{
	CardFrameView::AttachedToWindow();
	for (auto* button : fButtons)
		button->SetTarget(this);
	fDeepCheck->SetTarget(this);
}

void PowerCard::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	CardFrameView::SetPalette(palette);
	if (!palette)
		return;
	for (auto* label : {fNote, fDeepLabel, fStatus}) {
		label->SetViewColor(palette->cardBg);
		label->SetLowColor(palette->cardBg);
		label->SetHighColor(label == fStatus
			? palette->textSecondary : palette->textPrimary);
		label->Invalidate();
	}
	for (auto* button : fButtons) {
		button->SetViewColor(palette->cardBg);
		button->SetLowColor(palette->cardBg);
		button->Invalidate();
	}
	fDeepCheck->SetViewColor(palette->cardBg);
	fDeepCheck->SetLowColor(palette->cardBg);
	fDeepCheck->Invalidate();
}

void PowerCard::SetState(const PowerState& state, double currentMHz)
{
	const char* note = state.available ? ""
		: "This computer does not let Kanso change its processor speed.";
	for (int i = 0; i < 3; ++i) {
		bool chosen = state.profile == kProfiles[i].id;
		fButtons[i]->SetEnabled(!state.profile.empty());
		fButtons[i]->SetValue(chosen ? B_CONTROL_ON : B_CONTROL_OFF);
		if (chosen != fChosen[i]) {
			fChosen[i] = chosen;
			fButtons[i]->SetFont(chosen ? be_bold_font : be_plain_font);
			fButtons[i]->Invalidate();
		}
		if (chosen)
			note = kProfiles[i].note;
	}
	fNote->SetText(note);

	// A computer with one idle state has nothing to choose.
	if (state.idle.empty() != fDeepCheck->IsHidden(fDeepCheck)) {
		if (state.idle.empty()) {
			fDeepCheck->Hide();
			fDeepLabel->Hide();
		} else {
			fDeepCheck->Show();
			fDeepLabel->Show();
		}
	}
	fDeepCheck->SetValue(state.idle == "deep" ? B_CONTROL_ON : B_CONTROL_OFF);

	char text[160] = "";
	if (!state.error.empty()) {
		std::snprintf(text, sizeof(text), "Not changed: %s", state.error.c_str());
	} else if (state.maxMHz > 0.0) {
		std::snprintf(text, sizeof(text),
			"Now %.0f MHz  |  Allowed %.0f to %.0f MHz  |  Governor: %s",
			currentMHz, state.minMHz, state.maxMHz, state.governor.c_str());
	}
	fStatus->SetText(text);
}

void PowerCard::MessageReceived(BMessage* msg)
{
	BMessage request(MSG_SET_POWER);
	switch (msg->what) {
		case MSG_PROFILE: {
			int32 index = 0;
			if (msg->FindInt32("index", &index) != B_OK || index < 0 || index > 2)
				return;
			// Pressing the chosen button again would switch it off.
			for (int i = 0; i < 3; ++i)
				fButtons[i]->SetValue(i == index ? B_CONTROL_ON : B_CONTROL_OFF);
			request.AddString("request",
				(std::string("profile ") + kProfiles[index].id).c_str());
			break;
		}
		case MSG_DEEP:
			request.AddString("request",
				fDeepCheck->Value() == B_CONTROL_ON ? "idle deep" : "idle shallow");
			break;
		default:
			CardFrameView::MessageReceived(msg);
			return;
	}
	Window()->PostMessage(&request);
}
