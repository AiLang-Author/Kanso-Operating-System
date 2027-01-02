/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "RowView.h"

#include <map>
#include <stdlib.h>

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <ControlLook.h>
#include <GroupLayout.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <Slider.h>
#include <SpaceLayoutItem.h>
#include <StringView.h>
#include <TextControl.h>

#include "SettingsWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "RowView"


static const uint32 kMsgPicked = 'pick';
static const uint32 kMsgInvoked = 'invk';


// Says what it is set to, above its right end.
class ValueSlider : public BSlider {
public:
	ValueSlider(const Setting& setting)
		:
		BSlider("range", NULL, new BMessage(kMsgInvoked),
			setting.min / setting.step, setting.max / setting.step,
			B_HORIZONTAL),
		fStep(setting.step),
		fUnit(setting.unit)
	{
	}

	virtual const char* UpdateText() const
	{
		if (fUnit.IsEmpty())
			return NULL;
		fText = "";
		fText << Value() * fStep << fUnit;
		return fText.String();
	}

private:
	int32			fStep;
	BString			fUnit;
	mutable BString	fText;
};


BString
why_blocked(const Setting& setting, bool admin)
{
	if ((setting.flags & kAdmin) != 0 && !admin)
		return B_TRANSLATE("Administrator only");
	if (setting.blocked)
		return setting.blocked();
	return "";
}


RowView::RowView(const SettingRef& setting, SettingsWindow* window,
	float labelWidth)
	:
	BGroupView(B_HORIZONTAL, B_USE_DEFAULT_SPACING),
	fSetting(setting),
	fWindow(window),
	fControl(NULL),
	fMenuField(NULL),
	fNote(NULL)
{
	SetName(setting->label);
	BGroupLayout* layout = GroupLayout();
	const char* label = setting->label.String();
	float em = be_plain_font->Size();

	if (setting->kind == kNote) {
		fNote = new BStringView("note", label);
		if ((setting->flags & kSecondLine) != 0) {
			fNote->SetFontSize(em * 0.9f);
			layout->AddItem(BSpaceLayoutItem::CreateHorizontalStrut(labelWidth));
		}
		layout->AddView(fNote);
		layout->AddItem(BSpaceLayoutItem::CreateGlue());
		return;
	}

	if (setting->kind == kCheck) {
		fControl = new BCheckBox(label, label, new BMessage(kMsgInvoked));
		layout->AddView(fControl);
	} else {
		BStringView* name = new BStringView("label", label);
		name->SetExplicitSize(BSize(labelWidth, B_SIZE_UNSET));
		layout->AddView(name);
	}

	switch (setting->kind) {
		case kPick:
		{
			// _BuildMenu() marks and names the choice. The menu itself would
			// take the name of a group that was clicked.
			BPopUpMenu* menu = new BPopUpMenu("choices", false, false);
			fMenuField = new BMenuField("choice", NULL, menu);
			fMenuField->SetExplicitMinSize(BSize(em * 18, B_SIZE_UNSET));
			layout->AddView(fMenuField);
			break;
		}
		case kRange:
		{
			BSlider* slider = new ValueSlider(*setting);
			slider->SetHashMarks(B_HASH_MARKS_BOTTOM);
			slider->SetHashMarkCount(7);
			slider->SetLimitLabels(
				setting->minLabel.IsEmpty()
					? B_TRANSLATE("Low") : setting->minLabel.String(),
				setting->maxLabel.IsEmpty()
					? B_TRANSLATE("High") : setting->maxLabel.String());
			slider->SetExplicitSize(BSize(em * 22, B_SIZE_UNSET));
			fControl = slider;
			layout->AddView(slider);
			break;
		}
		case kText:
		{
			BTextControl* text = new BTextControl("text", NULL, "",
				new BMessage(kMsgInvoked));
			text->SetExplicitMinSize(BSize(em * 18, B_SIZE_UNSET));
			text->SetExplicitMaxSize(BSize(em * 26, B_SIZE_UNSET));
			fControl = text;
			layout->AddView(text);
			break;
		}
		case kButton:
			fControl = new BButton("button", setting->action,
				new BMessage(kMsgInvoked));
			layout->AddView(fControl);
			break;
		default:
			break;
	}

	fNote = new BStringView("why", "");
	fNote->SetFontSize(em * 0.9f);
	layout->AddView(fNote);
	layout->AddItem(BSpaceLayoutItem::CreateGlue());
}


void
RowView::AttachedToWindow()
{
	BGroupView::AttachedToWindow();
	AdoptParentColors();
	if (fControl != NULL)
		fControl->SetTarget(this);
	Update(true);
}


void
RowView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgPicked:
		{
			const char* value;
			if (message->FindString("value", &value) == B_OK)
				fWindow->Change(fSetting, value);
			break;
		}
		case kMsgInvoked:
			switch (fSetting->kind) {
				case kButton:
					fWindow->Press(fSetting);
					break;
				case kText:
					fWindow->Change(fSetting,
						static_cast<BTextControl*>(fControl)->Text());
					break;
				case kCheck:
					fWindow->Change(fSetting,
						on_off(fControl->Value() == B_CONTROL_ON));
					break;
				default:
					fWindow->Change(fSetting,
						number(fControl->Value() * fSetting->step));
					break;
			}
			break;
		default:
			BGroupView::MessageReceived(message);
	}
}


void
RowView::Update(bool force)
{
	if (fSetting->kind == kNote) {
		if (fSetting->get)
			fNote->SetText(fSetting->get());
		return;
	}

	BString why = why_blocked(*fSetting, fWindow->IsAdmin());
	if (why != fNote->Text())
		fNote->SetText(why);
	bool enabled = why.IsEmpty();

	BString value;
	if (fSetting->get)
		value = fSetting->get();

	switch (fSetting->kind) {
		case kPick:
			_BuildMenu();
			fMenuField->SetEnabled(enabled);
			return;
		case kCheck:
			fControl->SetValue(value == "on" ? B_CONTROL_ON : B_CONTROL_OFF);
			// A value nobody could read must not look like "off".
			enabled = enabled && !value.IsEmpty();
			break;
		case kRange:
			if (!value.IsEmpty())
				fControl->SetValue(atoi(value.String()) / fSetting->step);
			enabled = enabled && !value.IsEmpty();
			break;
		case kText:
		{
			BTextControl* text = static_cast<BTextControl*>(fControl);
			if ((force || !text->TextView()->IsFocus())
				&& value != text->Text()) {
				text->SetText(value);
			}
			break;
		}
		default:
			break;
	}
	if (fControl->IsEnabled() != enabled)
		fControl->SetEnabled(enabled);
}


void
RowView::_BuildMenu()
{
	BString value = fSetting->get ? fSetting->get() : BString();
	std::vector<Choice> choices;
	if (fSetting->choices)
		choices = fSetting->choices();

	// Rebuilding an unchanged menu would close it under the pointer.
	BString state(value);
	state << "\n" << (int32)choices.size();
	for (const Choice& choice : choices)
		state << "\n" << choice.value << "\t" << choice.label;
	if (state == fMenuState)
		return;
	fMenuState = state;

	BMenu* menu = fMenuField->Menu();
	menu->RemoveItems(0, menu->CountItems(), true);

	std::map<BString, BMenu*> groups;
	BMenuItem* marked = NULL;
	BString markedLabel;
	for (const Choice& choice : choices) {
		BMessage* message = new BMessage(kMsgPicked);
		message->AddString("value", choice.value);
		BMenu* into = menu;
		BString label = choice.label;
		int32 slash = label.FindFirst('/');
		if ((fSetting->flags & kGrouped) != 0 && slash > 0) {
			BString group(label, slash);
			label.Remove(0, slash + 1);
			BMenu*& sub = groups[group];
			if (sub == NULL) {
				sub = new BMenu(group);
				menu->AddItem(sub);
			}
			into = sub;
		}
		BMenuItem* item = new BMenuItem(label, message);
		into->AddItem(item);
		if (choice.value == value) {
			marked = item;
			markedLabel = label;
		}
	}
	for (auto& group : groups)
		group.second->SetTargetForItems(this);
	menu->SetTargetForItems(this);

	if (marked != NULL)
		marked->SetMarked(true);
	else
		markedLabel = value.IsEmpty() ? BString(B_TRANSLATE("Not known")) : value;
	if (fMenuField->MenuItem() != NULL)
		fMenuField->MenuItem()->SetLabel(markedLabel);
}
