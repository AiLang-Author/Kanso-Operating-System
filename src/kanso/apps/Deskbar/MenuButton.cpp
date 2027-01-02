#include "MenuButton.h"

#include <Bitmap.h>
#include <ControlLook.h>
#include <IconUtils.h>
#include <InterfaceDefs.h>
#include <Menu.h>

#include <algorithm>

#include <math.h>

#include "ResourceSet.h"


// A dead receiver must not hold the menu.
static const bigtime_t kInvokeTimeout = 5000000;

static const int32 kIconSize = 20;


MenuButton::MenuButton(const char* label, BMessage* message, int32 icon)
	:
	MenuButton(label, message, _DeskbarIcon(icon))
{
}


MenuButton::MenuButton(BMenu* submenu, BMessage* message, int32 icon)
	:
	MenuButton(submenu, message, _DeskbarIcon(icon))
{
}


MenuButton::MenuButton(const char* label, BMessage* message, BBitmap* icon)
	:
	BMenuItem(label, message),
	fIcon(icon)
{
	SetTimeout(kInvokeTimeout);
}


MenuButton::MenuButton(BMenu* submenu, BMessage* message, BBitmap* icon)
	:
	BMenuItem(submenu, message),
	fIcon(icon)
{
	SetTimeout(kInvokeTimeout);
}


MenuButton::~MenuButton()
{
}


/*static*/ BRect
MenuButton::Margins()
{
	float spacing = be_control_look->DefaultLabelSpacing();
	float edge = ceilf(spacing / 3);
	return BRect(ceilf(spacing * 4 / 3), edge, ceilf(spacing * 5 / 3), edge);
}


/*static*/ BRect
MenuButton::IconFrame()
{
	return BRect(BPoint(0, 0),
		be_control_look->ComposeIconSize(kIconSize));
}


/*static*/ BBitmap*
MenuButton::MakeIcon(const void* data, size_t size)
{
	if (data == NULL || size == 0)
		return NULL;
	BBitmap* icon = new BBitmap(IconFrame(), B_RGBA32);
	if (icon->InitCheck() != B_OK || BIconUtils::GetVectorIcon(
			(const uint8*)data, size, icon) != B_OK) {
		delete icon;
		return NULL;
	}
	return icon;
}


/*static*/ BBitmap*
MenuButton::_DeskbarIcon(int32 id)
{
	size_t size = 0;
	const void* data = AppResSet()->FindResource(B_VECTOR_ICON_TYPE, id,
		&size);
	return MakeIcon(data, size);
}


void
MenuButton::GetContentSize(float* width, float* height)
{
	BMenuItem::GetContentSize(width, height);

	// A row without a picture keeps its place, so that the names line up.
	BRect icon = IconFrame();
	*width += icon.Width() + 1 + be_control_look->DefaultLabelSpacing();
	*height = std::max(*height, icon.Height() + 1);
}


void
MenuButton::DrawContent()
{
	BMenu* menu = Menu();
	BRect row = Frame();
	BRect icon = IconFrame();
	BPoint where = ContentLocation();

	font_height font;
	menu->GetFontHeight(&font);
	float text = ceilf(font.ascent) + ceilf(font.descent);
	menu->MovePenTo(where.x + icon.Width() + 1
			+ be_control_look->DefaultLabelSpacing(),
		row.top + floorf((row.Height() + 1 - text) / 2));
	BMenuItem::DrawContent();

	if (fIcon == NULL)
		return;
	menu->PushState();
	menu->SetDrawingMode(B_OP_ALPHA);
	if (!IsEnabled()) {
		menu->SetHighColor(0, 0, 0, 64);
		menu->SetBlendingMode(B_CONSTANT_ALPHA, B_ALPHA_OVERLAY);
	}
	menu->DrawBitmap(fIcon.get(), BPoint(where.x,
		row.top + floorf((row.Height() - icon.Height()) / 2)));
	menu->PopState();
}


void
MenuButton::Draw()
{
	BMenu* menu = Menu();
	rgb_color back = ui_color(B_MENU_BACKGROUND_COLOR);
	bool raised = IsSelected() && (IsEnabled() || Submenu() != NULL);

	// Every row is in a box. Under the pointer the box is a raised button.
	BRect rect = Frame().InsetByCopy(2, 0);
	rect.bottom--;
	float radius = ceilf(be_control_look->DefaultLabelSpacing() / 2);

	menu->PushState();
	if (!raised) {
		menu->SetHighColor(tint_color(back, B_DARKEN_1_TINT));
		menu->StrokeRoundRect(rect, radius, radius);
	} else {
		rgb_color face = tint_color(back, B_LIGHTEN_1_TINT);
		be_control_look->DrawButtonFrame(menu, rect, rect, radius, face,
			back);
		be_control_look->DrawButtonBackground(menu, rect, rect, radius, face);
		back = face;
	}
	rgb_color text = ui_color(B_MENU_ITEM_TEXT_COLOR);
	if (!IsEnabled())
		text = tint_color(back, B_DISABLED_LABEL_TINT);
	menu->SetLowColor(back);
	menu->SetHighColor(text);
	menu->SetDrawingMode(B_OP_OVER);
	DrawContent();

	if (Submenu() != NULL) {
		BRect row = Frame();
		float size = roundf(be_control_look->DefaultLabelSpacing() * 2);
		BRect arrow(0, 0, size, size);
		arrow.OffsetTo(row.right - size - 4,
			row.top + floorf((row.Height() - size) / 2));
		be_control_look->DrawArrowShape(menu, arrow, arrow, text,
			BControlLook::B_RIGHT_ARROW, 0, B_NO_TINT);
	}
	menu->PopState();
}


//	#pragma mark - ButtonMenu


ButtonMenu::ButtonMenu(const char* name)
	:
	BMenu(name)
{
	BRect margins = MenuButton::Margins();
	SetItemMargins(margins.left, margins.top, margins.right, margins.bottom);
}
