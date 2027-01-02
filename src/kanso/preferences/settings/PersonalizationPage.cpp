/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include <Catalog.h>
#include <DefaultColors.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Dragger.h>
#include <Font.h>
#include <fs_attr.h>
#include <InterfaceDefs.h>
#include <Message.h>
#include <Messenger.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Path.h>
#include <ServerReadOnlyMemory.h>
#include <Window.h>

#include <be_apps/Tracker/Background.h>
#include <notification/Notifications.h>

#include "OpenProgram.h"
#include "Setting.h"
#include "ShellSettings.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "PersonalizationPage"


extern void _set_system_font_(const char* which, font_family family,
	font_style style, float size);
extern status_t get_subpixel_antialiasing(bool* subpix);
extern void set_subpixel_antialiasing(bool subpix);

static const char* const kDeskbar = "application/x-vnd.Be-TSKB";
static const char* const kFileManager = "application/x-vnd.Kanso-FileManager";
static const char* const kNoPicture = "(none)";


// #pragma mark - Look


/*!	All colors of the light or the dark set, or the ones in use. */
static BMessage
color_set(const char* name)
{
	BMessage colors;
	for (int32 i = 0; i < kColorWhichCount; i++) {
		color_which which = index_to_color_which(i);
		// The table has one index more than there are colors.
		if (which > B_FAILURE_COLOR)
			continue;
		const char* key = ui_color_name(which);
		colors.AddColor(key, strcmp(name, "now") == 0 ? ui_color(which)
			: BPrivate::GetSystemColor(which, strcmp(name, "dark") == 0));
	}
	return colors;
}


static bool
in_use(const char* name)
{
	return color_set(name).HasSameData(color_set("now"));
}


static BString
colors_now()
{
	return in_use("light") ? "light" : in_use("dark") ? "dark" : "custom";
}


/*!	The plain font. be_plain_font is the one this program started with, so
	what is set here is kept beside it.
*/
struct PlainFont {
	BString	family;
	BString	style;
	float	size;
};


static PlainFont&
plain_font()
{
	static PlainFont font;
	if (font.family.IsEmpty()) {
		font_family family;
		font_style style;
		be_plain_font->GetFamilyAndStyle(&family, &style);
		font.family = family;
		font.style = style;
		font.size = be_plain_font->Size();
	}
	return font;
}


/*!	Another font may not have the style in use. Its regular one is next, and
	then its first.
*/
static status_t
set_plain_font(const char* familyName, float size)
{
	font_family family;
	strlcpy(family, familyName, sizeof(family));
	BString chosen;
	int32 best = 0;
	int32 count = count_font_styles(family);
	for (int32 i = 0; i < count; i++) {
		font_style style;
		if (get_font_style(family, i, &style) != B_OK)
			continue;
		int32 rank = plain_font().style == style ? 3
			: strcmp(style, "Regular") == 0 || strcmp(style, "Book") == 0
			? 2 : 1;
		if (rank > best) {
			best = rank;
			chosen = style;
		}
	}
	if (best == 0)
		return B_NAME_NOT_FOUND;
	font_style style;
	strlcpy(style, chosen, sizeof(style));
	_set_system_font_("plain", family, style, size);
	plain_font().family = family;
	plain_font().style = style;
	plain_font().size = size;
	return B_OK;
}


static void
add_look_tab(Page& page)
{
	Tab& tab = page.Add("look", B_TRANSLATE("Look"));

	Setting& colors = tab.Add(kPick, B_TRANSLATE("Colors"));
	// The person's own colors, kept while another set is tried out.
	std::shared_ptr<BMessage> own = std::make_shared<BMessage>();
	if (colors_now() == "custom")
		*own = color_set("now");
	colors.choices = [own]() {
		std::vector<Choice> list = choices_of({"light", B_TRANSLATE("Light"),
			"dark", B_TRANSLATE("Dark")});
		if (!own->IsEmpty() || colors_now() == "custom") {
			Choice custom;
			custom.value = "custom";
			custom.label = B_TRANSLATE("Custom");
			list.push_back(custom);
		}
		return list;
	};
	colors.get = colors_now;
	colors.set = [own](const BString& value) -> status_t {
		if (colors_now() == "custom")
			*own = color_set("now");
		BMessage set = value == "custom" ? *own : color_set(value);
		if (set.IsEmpty())
			return B_BAD_VALUE;
		set_ui_colors(&set);
		return B_OK;
	};

	Setting& font = tab.Add(kPick, B_TRANSLATE("Plain font"));
	font.choices = []() {
		std::vector<Choice> list;
		int32 count = count_font_families();
		for (int32 i = 0; i < count; i++) {
			font_family family;
			if (get_font_family(i, &family) != B_OK)
				continue;
			Choice choice;
			choice.value = family;
			choice.label = family;
			list.push_back(choice);
		}
		std::sort(list.begin(), list.end(),
			[](const Choice& a, const Choice& b) {
				return a.label.ICompare(b.label) < 0;
			});
		return list;
	};
	font.get = []() { return plain_font().family; };
	font.set = [](const BString& value) {
		return set_plain_font(value, plain_font().size);
	};

	Setting& size = tab.Add(kPick, B_TRANSLATE("Font size"));
	size.choices = []() {
		std::vector<Choice> list;
		int32 now = (int32)plain_font().size;
		std::vector<int32> sizes = {8, 9, 10, 11, 12, 13, 14, 16, 18, 21, 24,
			28, 32, 36};
		if (std::find(sizes.begin(), sizes.end(), now) == sizes.end())
			sizes.push_back(now);
		std::sort(sizes.begin(), sizes.end());
		for (int32 one : sizes) {
			Choice choice;
			choice.value = choice.label = number(one);
			list.push_back(choice);
		}
		return list;
	};
	size.get = []() { return number((int64)plain_font().size); };
	size.set = [](const BString& value) {
		return set_plain_font(plain_font().family, atoi(value.String()));
	};
	tab.Note(B_TRANSLATE("Open windows keep their font until they are opened "
		"again.")).flags = kSecondLine;

	Setting& smooth = tab.Add(kPick, B_TRANSLATE("Antialiasing type"),
		kAdvanced);
	smooth.standard = "lcd";
	smooth.choices = []() {
		return choices_of({"gray", B_TRANSLATE("Grayscale"),
			"lcd", B_TRANSLATE("LCD subpixel")});
	};
	smooth.get = []() {
		bool subpixel;
		return BString(get_subpixel_antialiasing(&subpixel) != B_OK ? ""
			: subpixel ? "lcd" : "gray");
	};
	smooth.set = [](const BString& value) -> status_t {
		set_subpixel_antialiasing(value == "lcd");
		return B_OK;
	};

	add_program_button(tab, B_TRANSLATE("Single colors, decorator, fonts"),
		B_TRANSLATE("Edit" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-Appearance", kAdvanced);
}


// #pragma mark - Desktop


static status_t
desktop_node(BNode& node)
{
	BPath path;
	status_t status = find_directory(B_DESKTOP_DIRECTORY, &path);
	return status == B_OK ? node.SetTo(path.Path()) : status;
}


static BMessage
read_background()
{
	BMessage info;
	BNode node;
	attr_info attribute;
	if (desktop_node(node) != B_OK
		|| node.GetAttrInfo(B_BACKGROUND_INFO, &attribute) != B_OK
		|| attribute.size <= 0) {
		return info;
	}
	std::vector<char> data(attribute.size);
	if (node.ReadAttr(B_BACKGROUND_INFO, attribute.type, 0, data.data(),
			data.size()) != (ssize_t)data.size()
		|| info.Unflatten(data.data()) != B_OK) {
		info.MakeEmpty();
	}
	return info;
}


/*!	Changes the picture that is on all workspaces, and leaves what is not
	named in `change` alone.
*/
static status_t
change_background(const std::function<void(BMessage&)>& change)
{
	BMessage info = read_background();
	if (!info.HasString(B_BACKGROUND_IMAGE)) {
		info.AddString(B_BACKGROUND_IMAGE, "");
		info.AddInt32(B_BACKGROUND_WORKSPACES, B_ALL_WORKSPACES);
		info.AddInt32(B_BACKGROUND_MODE, B_BACKGROUND_MODE_TILED);
		info.AddPoint(B_BACKGROUND_ORIGIN, BPoint(0, 0));
		info.AddBool(B_BACKGROUND_TEXT_OUTLINE, true);
	}
	change(info);

	BNode node;
	status_t status = desktop_node(node);
	if (status != B_OK)
		return status;
	std::vector<char> data(info.FlattenedSize());
	status = info.Flatten(data.data(), data.size());
	if (status != B_OK)
		return status;
	ssize_t written = node.WriteAttr(B_BACKGROUND_INFO, B_MESSAGE_TYPE, 0,
		data.data(), data.size());
	if (written < 0)
		return written;
	if (written != (ssize_t)data.size())
		return B_IO_ERROR;
	BMessage restore(B_RESTORE_BACKGROUND_IMAGE);
	return BMessenger(kFileManager).SendMessage(&restore);
}


static BString
several_backgrounds()
{
	return read_background().HasString(B_BACKGROUND_IMAGE, 1)
		? B_TRANSLATE("Set per workspace, in Backgrounds") : "";
}


static BString
file_name(const char* path)
{
	const char* slash = strrchr(path, '/');
	return slash != NULL ? slash + 1 : path;
}


/*!	None, the picture in use, and the other pictures next to it. */
static std::vector<Choice>
pictures()
{
	std::vector<Choice> list
		= choices_of({kNoPicture, B_TRANSLATE("None")});
	BString now(read_background().GetString(B_BACKGROUND_IMAGE, ""));
	if (now.IsEmpty())
		return list;
	Choice current;
	current.value = now;
	current.label = file_name(now);
	list.push_back(current);

	BPath folder;
	if (BPath(now).GetParent(&folder) != B_OK)
		return list;
	BDirectory directory(folder.Path());
	BEntry entry;
	while (list.size() < 60 && directory.GetNextEntry(&entry) == B_OK) {
		BPath path;
		BNode node(&entry);
		char type[B_MIME_TYPE_LENGTH];
		if (entry.GetPath(&path) != B_OK || now == path.Path()
			|| BNodeInfo(&node).GetType(type) != B_OK
			|| strncmp(type, "image/", 6) != 0) {
			continue;
		}
		Choice choice;
		choice.value = path.Path();
		choice.label = path.Leaf();
		list.push_back(choice);
	}
	return list;
}


static void
add_desktop_tab(Page& page)
{
	Tab& tab = page.Add("desktop", B_TRANSLATE("Desktop"));

	Setting& picture = tab.Add(kPick, B_TRANSLATE("Background"));
	picture.choices = pictures;
	picture.blocked = several_backgrounds;
	picture.get = []() {
		BString path(read_background().GetString(B_BACKGROUND_IMAGE, ""));
		return path.IsEmpty() ? BString(kNoPicture) : path;
	};
	picture.set = [](const BString& value) {
		return change_background([&](BMessage& info) {
			info.ReplaceString(B_BACKGROUND_IMAGE,
				value == kNoPicture ? "" : value.String());
		});
	};

	Setting& mode = tab.Add(kPick, B_TRANSLATE("Placement"));
	mode.choices = []() {
		std::vector<Choice> list(4);
		list[0].value = number(B_BACKGROUND_MODE_USE_ORIGIN);
		list[0].label = B_TRANSLATE("Manual");
		list[1].value = number(B_BACKGROUND_MODE_CENTERED);
		list[1].label = B_TRANSLATE("Center");
		list[2].value = number(B_BACKGROUND_MODE_SCALED);
		list[2].label = B_TRANSLATE("Scale to fit");
		list[3].value = number(B_BACKGROUND_MODE_TILED);
		list[3].label = B_TRANSLATE("Tile");
		return list;
	};
	mode.blocked = []() {
		BString why = several_backgrounds();
		if (why.IsEmpty() && BString(read_background()
				.GetString(B_BACKGROUND_IMAGE, "")).IsEmpty()) {
			why = B_TRANSLATE("There is no picture");
		}
		return why;
	};
	mode.get = []() {
		return number(read_background().GetInt32(B_BACKGROUND_MODE,
			B_BACKGROUND_MODE_TILED));
	};
	mode.set = [](const BString& value) {
		return change_background([&](BMessage& info) {
			info.ReplaceInt32(B_BACKGROUND_MODE, atoi(value.String()));
		});
	};

	Setting& handles = tab.Add(kCheck, B_TRANSLATE("Show replicant handles"),
		kAdvanced);
	handles.get = []() {
		return on_off(BDragger::AreDraggersDrawn());
	};
	handles.set = [](const BString& value) {
		return value == "on" ? BDragger::ShowAllDraggers()
			: BDragger::HideAllDraggers();
	};

	Setting& outline = tab.Add(kCheck, B_TRANSLATE("Icon label outline"),
		kAdvanced);
	outline.blocked = several_backgrounds;
	outline.get = []() {
		return on_off(read_background().GetBool(B_BACKGROUND_TEXT_OUTLINE,
			true));
	};
	outline.set = [](const BString& value) {
		return change_background([&](BMessage& info) {
			info.ReplaceBool(B_BACKGROUND_TEXT_OUTLINE, value == "on");
		});
	};

	add_program_button(tab, B_TRANSLATE("Another picture, color, workspaces"),
		B_TRANSLATE("Choose" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-Backgrounds");
}


// #pragma mark - Deskbar and File Manager


struct ShellState {
	BMessage	values;
	bool		read = false;
};


typedef std::shared_ptr<ShellState> ShellRef;


static status_t
ask_shell(const char* signature, BMessage& request, BMessage* reply)
{
	status_t status = BMessenger(signature).SendMessage(&request, reply,
		2000000, 3000000);
	if (status == B_OK && reply->what != kMsgShellSettings)
		status = B_NOT_SUPPORTED;
	return status;
}


static ShellRef
add_shell(Tab& tab, const char* signature)
{
	ShellRef state = std::make_shared<ShellState>();
	BString program(signature);
	tab.load = [state, program]() -> std::function<void()> {
		ShellState now;
		now.read = true;
		BMessage request(kMsgGetShellSettings);
		if (ask_shell(program, request, &now.values) != B_OK)
			now.values.MakeEmpty();
		return [state, now]() { *state = now; };
	};
	return state;
}


static BString
no_answer(const ShellRef& state, const char* name)
{
	return state->read && !state->values.HasBool(name)
			&& !state->values.HasInt32(name)
		? B_TRANSLATE("The program is not running") : "";
}


static Setting&
add_shell_box(Tab& tab, const ShellRef& state, const char* signature,
	const char* label, const char* name, uint32 flags = 0,
	const char* standard = "")
{
	Setting& setting = tab.Add(kCheck, label, flags);
	setting.standard = standard;
	setting.blocked = [state, name]() { return no_answer(state, name); };
	setting.get = [state, name]() {
		bool on;
		return state->values.FindBool(name, &on) == B_OK ? on_off(on)
			: BString();
	};
	setting.set = [state, name, signature](const BString& value) {
		BMessage request(kMsgSetShellSettings);
		request.AddBool(name, value == "on");
		BMessage reply;
		status_t status = ask_shell(signature, request, &reply);
		if (status == B_OK)
			state->values = reply;
		return status;
	};
	return setting;
}


static Setting&
add_shell_number(Tab& tab, const ShellRef& state, SettingKind kind,
	const char* label, const char* name, int32 min, int32 max, int32 step,
	uint32 flags = 0, const char* standard = "")
{
	Setting& setting = tab.Add(kind, label, flags);
	setting.standard = standard;
	setting.min = min / step;
	setting.max = max / step;
	setting.blocked = [state, name]() { return no_answer(state, name); };
	setting.get = [state, name, step]() {
		int32 value;
		return state->values.FindInt32(name, &value) == B_OK
			? number(value / step) : BString();
	};
	setting.set = [=](const BString& text) -> status_t {
		char* end;
		long value = strtol(text.String(), &end, 10) * step;
		if (text.IsEmpty() || *end != '\0' || value < min || value > max)
			return B_BAD_VALUE;
		BMessage request(kMsgSetShellSettings);
		request.AddInt32(name, value);
		BMessage reply;
		status_t status = ask_shell(kDeskbar, request, &reply);
		if (status == B_OK)
			state->values = reply;
		return status;
	};
	return setting;
}


static void
add_deskbar_tab(Page& page)
{
	Tab& tab = page.Add("deskbar", B_TRANSLATE("Deskbar"));
	ShellRef state = add_shell(tab, kDeskbar);

	add_shell_box(tab, state, kDeskbar, B_TRANSLATE("Auto-hide"),
		kShellAutoHide);
	add_shell_box(tab, state, kDeskbar, B_TRANSLATE("Always on top"),
		kShellAlwaysOnTop);
	Setting& raise = add_shell_box(tab, state, kDeskbar,
		B_TRANSLATE("Auto-raise"), kShellAutoRaise, kAdvanced, "off");
	raise.blocked = [state]() {
		return state->values.GetBool(kShellAlwaysOnTop, false)
			? BString(B_TRANSLATE("It is always on top"))
			: no_answer(state, kShellAutoRaise);
	};
	Setting& size = add_shell_number(tab, state, kRange,
		B_TRANSLATE("Icon size"), kShellIconSize, 16, 96, 8);
	size.minLabel = B_TRANSLATE("Small");
	size.maxLabel = B_TRANSLATE("Large");
	add_shell_box(tab, state, kDeskbar,
		B_TRANSLATE("Sort running programs by name"), kShellSortPrograms,
		kAdvanced, "off");
	add_shell_box(tab, state, kDeskbar, B_TRANSLATE("Hide program names"),
		kShellHideLabels, kAdvanced, "off");
	add_shell_number(tab, state, kText, B_TRANSLATE("Recent documents"),
		kShellRecentDocuments, 0, 50, 1, kAdvanced, "10");
	add_shell_number(tab, state, kText, B_TRANSLATE("Recent folders"),
		kShellRecentFolders, 0, 50, 1, kAdvanced, "10");
	add_shell_number(tab, state, kText, B_TRANSLATE("Recent programs"),
		kShellRecentPrograms, 0, 50, 1, kAdvanced, "10");
}


static void
add_file_manager_tab(Page& page)
{
	Tab& tab = page.Add("files", B_TRANSLATE("File Manager"));
	ShellRef state = add_shell(tab, kFileManager);

	add_shell_box(tab, state, kFileManager,
		B_TRANSLATE("Show disks on the Desktop"), kShellDisksOnDesktop);
	add_shell_box(tab, state, kFileManager,
		B_TRANSLATE("Open folders in the same window"), kShellSingleWindow);
	Setting& navigator = add_shell_box(tab, state, kFileManager,
		B_TRANSLATE("Show folder path in the window"), kShellNavigator);
	navigator.blocked = [state]() {
		BString why = no_answer(state, kShellNavigator);
		if (why.IsEmpty() && state->read
			&& !state->values.GetBool(kShellSingleWindow, false)) {
			why = B_TRANSLATE("Only when folders open in the same window");
		}
		return why;
	};
	add_shell_box(tab, state, kFileManager,
		B_TRANSLATE("List folders first"), kShellFoldersFirst);
	add_shell_box(tab, state, kFileManager,
		B_TRANSLATE("Show small previews of pictures"), kShellThumbnails);
	add_shell_box(tab, state, kFileManager,
		B_TRANSLATE("Show the full path in the window title"),
		kShellFullPath, kAdvanced, "off");
	add_shell_box(tab, state, kFileManager,
		B_TRANSLATE("Hide files whose name starts with a dot"),
		kShellHideDotFiles, kAdvanced);
	add_program_button(tab, B_TRANSLATE("File types"),
		B_TRANSLATE("Open" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-FileTypes", kAdvanced);
	add_program_button(tab, B_TRANSLATE("Data translations"),
		B_TRANSLATE("Open" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-DataTranslations", kAdvanced);
}


// #pragma mark - Notifications


static status_t
notifications_path(BPath& path)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	return status == B_OK ? path.Append(kSettingsFile) : status;
}


static BMessage
read_notifications()
{
	BMessage settings;
	BPath path;
	if (notifications_path(path) == B_OK) {
		BFile file(path.Path(), B_READ_ONLY);
		if (settings.Unflatten(&file) != B_OK)
			settings.MakeEmpty();
	}
	return settings;
}


/*!	The notification server watches this file and reads it again. */
static status_t
write_notifications(const std::function<void(BMessage&)>& change)
{
	BPath path;
	status_t status = notifications_path(path);
	if (status != B_OK)
		return status;
	BPath folder;
	if ((status = path.GetParent(&folder)) != B_OK
		|| (status = create_directory(folder.Path(), 0755)) != B_OK) {
		return status;
	}
	BMessage settings = read_notifications();
	change(settings);
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if ((status = file.InitCheck()) != B_OK)
		return status;
	return settings.Flatten(&file);
}


static void
add_notifications_tab(Page& page)
{
	Tab& tab = page.Add("notifications", B_TRANSLATE("Notifications"));

	Setting& on = tab.Add(kCheck, B_TRANSLATE("Enable notifications"));
	on.get = []() {
		return on_off(read_notifications().GetBool(kAutoStartName,
			kDefaultAutoStart));
	};
	on.set = [](const BString& value) {
		return write_notifications([&](BMessage& settings) {
			settings.SetBool(kAutoStartName, value == "on");
		});
	};

	Setting& time = tab.Add(kRange, B_TRANSLATE("Duration"));
	time.min = kMinimumTimeout;
	time.max = kMaximumTimeout;
	time.minLabel = B_TRANSLATE("3 seconds");
	time.maxLabel = B_TRANSLATE("30 seconds");
	time.get = []() {
		return number(read_notifications().GetInt32(kTimeoutName,
			kDefaultTimeout));
	};
	time.set = [](const BString& value) {
		return write_notifications([&](BMessage& settings) {
			settings.SetInt32(kTimeoutName, atoi(value.String()));
		});
	};

	Setting& place = tab.Add(kPick, B_TRANSLATE("Position"), kAdvanced);
	place.standard = number(kDefaultNotificationPosition);
	place.choices = []() {
		std::vector<Choice> list(5);
		list[0].value = number(B_FOLLOW_DESKBAR);
		list[0].label = B_TRANSLATE("Follow Deskbar");
		list[1].value = number(B_FOLLOW_TOP | B_FOLLOW_RIGHT);
		list[1].label = B_TRANSLATE("Upper right");
		list[2].value = number(B_FOLLOW_TOP | B_FOLLOW_LEFT);
		list[2].label = B_TRANSLATE("Upper left");
		list[3].value = number(B_FOLLOW_BOTTOM | B_FOLLOW_RIGHT);
		list[3].label = B_TRANSLATE("Lower right");
		list[4].value = number(B_FOLLOW_BOTTOM | B_FOLLOW_LEFT);
		list[4].label = B_TRANSLATE("Lower left");
		return list;
	};
	place.get = []() {
		return number((uint32)read_notifications().GetInt32(
			kNotificationPositionName, kDefaultNotificationPosition));
	};
	place.set = [](const BString& value) {
		return write_notifications([&](BMessage& settings) {
			settings.SetInt32(kNotificationPositionName,
				(int32)strtoul(value.String(), NULL, 10));
		});
	};

	add_program_button(tab, B_TRANSLATE("Per application"),
		B_TRANSLATE("Choose applications" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-Notifications");
}


Page
make_personalization_page()
{
	Page page;
	page.id = "personalization";
	page.name = B_TRANSLATE("Personalization");
	add_look_tab(page);
	add_desktop_tab(page);
	add_deskbar_tab(page);
	add_file_manager_tab(page);
	add_notifications_tab(page);
	return page;
}
