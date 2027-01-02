#ifndef DESKBAR_MENU_BUTTON_H
#define DESKBAR_MENU_BUTTON_H

// A row of the Start menu: a picture, a name, and a raised button under it
// while the pointer is on it. A row with a submenu opens it to the side.

#include <Menu.h>
#include <MenuItem.h>

#include <memory>

class BBitmap;


class MenuButton : public BMenuItem {
public:
	// The picture is a vector icon of Deskbar (icons.h), or NULL data.
								MenuButton(const char* label,
									BMessage* message, int32 icon);
								MenuButton(BMenu* submenu, BMessage* message,
									int32 icon);
	// Takes the picture.
								MenuButton(const char* label,
									BMessage* message, BBitmap* icon);
								MenuButton(BMenu* submenu, BMessage* message,
									BBitmap* icon);
	virtual						~MenuButton();

	// The space around the content of a row, for BMenu::SetItemMargins().
	static	BRect				Margins();

	// The size of a row's picture, and one drawn from vector data. NULL when
	// the data is no icon.
	static	BRect				IconFrame();
	static	BBitmap*			MakeIcon(const void* data, size_t size);

protected:
	virtual	void				GetContentSize(float* width, float* height);
	virtual	void				DrawContent();
	virtual	void				Draw();

private:
	static	BBitmap*			_DeskbarIcon(int32 id);

			std::unique_ptr<BBitmap> fIcon;
};


// A menu of these rows.
class ButtonMenu : public BMenu {
public:
								ButtonMenu(const char* name);
};


#endif
