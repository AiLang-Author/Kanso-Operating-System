#include "Internal.h"

#include <kanso/plugin/Formats.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

namespace {

struct EditorRecord {
	kanso_plugin_format format;
	Window parent;
};

std::mutex gEditorsMu;
std::unordered_map<Window, EditorRecord> gEditors;

const kanso_plugin_format_info kFormats[] = {
	{
		KANSO_PLUGIN_LADSPA,
		"LADSPA",
		0,
		0,
		"audio only (descriptor->run); no editor"
	},
	{
		KANSO_PLUGIN_LV2,
		"LV2",
		1,
		1,
		"suil parent is this Window; UI type " KANSO_LV2_UI_X11
	},
	{
		KANSO_PLUGIN_CLAP,
		"CLAP",
		1,
		1,
		"clap_window.api = \"" KANSO_CLAP_WINDOW_API_X11
			"\"; clap_window.x11 = this Window; gui->set_parent"
	},
	{
		KANSO_PLUGIN_VST3,
		"VST3",
		1,
		1,
		"IPlugView::attached(this Window, \"" KANSO_VST3_PLATFORM_X11 "\")"
	},
	{
		KANSO_PLUGIN_VST2,
		"VST2",
		1,
		1,
		"dispatcher(effEditOpen=14, value=Display*, ptr=this Window); "
		"no proprietary SDK"
	}
};

const kanso_plugin_format_info*
find_format(kanso_plugin_format format)
{
	for (size_t i = 0; i < sizeof(kFormats) / sizeof(kFormats[0]); i++) {
		if (kFormats[i].format == format)
			return &kFormats[i];
	}
	return NULL;
}

void
fill_attach(kanso_plugin_format format, Window window, Window parent,
	Display* display, kanso_plugin_attach* out)
{
	memset(out, 0, sizeof(*out));
	out->format = format;
	out->window = window;
	out->transient_for = parent;
	out->display = display;
	out->vst2_opcode_open = -1;
	out->vst2_opcode_close = -1;
	out->vst2_opcode_get_rect = -1;
	out->vst2_opcode_idle = -1;
	switch (format) {
		case KANSO_PLUGIN_VST2:
			out->platform = "X11";
			out->vst2_opcode_open = KANSO_VST2_EFF_EDIT_OPEN;
			out->vst2_opcode_close = KANSO_VST2_EFF_EDIT_CLOSE;
			out->vst2_opcode_get_rect = KANSO_VST2_EFF_EDIT_GET_RECT;
			out->vst2_opcode_idle = KANSO_VST2_EFF_EDIT_IDLE;
			break;
		case KANSO_PLUGIN_VST3:
			out->platform = KANSO_VST3_PLATFORM_X11;
			break;
		case KANSO_PLUGIN_CLAP:
			out->platform = KANSO_CLAP_WINDOW_API_X11;
			break;
		case KANSO_PLUGIN_LV2:
			out->platform = KANSO_LV2_UI_X11;
			break;
		default:
			out->platform = NULL;
			break;
	}
}

unsigned long
panel_pixel(kanso_plugin_format format)
{
	switch (format) {
		case KANSO_PLUGIN_LV2:
			return 0x001e3a32;
		case KANSO_PLUGIN_CLAP:
			return 0x00243848;
		case KANSO_PLUGIN_VST3:
			return 0x00403018;
		case KANSO_PLUGIN_VST2:
			return 0x00301838;
		default:
			return 0x00302818;
	}
}

}

const kanso_plugin_format_info*
kanso_plugin_formats(int* count)
{
	if (count != NULL)
		*count = static_cast<int>(sizeof(kFormats) / sizeof(kFormats[0]));
	return kFormats;
}

Window
kanso_plugin_editor_open(Display* display, Window parent,
	kanso_plugin_format format, const char* plugin_name,
	int x, int y, unsigned width, unsigned height)
{
	const kanso_plugin_format_info* info = find_format(format);
	if (display == NULL || info == NULL || plugin_name == NULL)
		return None;
	if (!info->has_editor || !info->editor_is_x11) {
		fprintf(stderr, "kanso plugin: %s has no X11 editor\n", info->name);
		return None;
	}
	if (width == 0)
		width = 380;
	if (height == 0)
		height = 260;

	Window id = kanso_x11_create(display, x, y, width, height,
		0, 1, parent);
	if (id == None)
		return None;

	char title[192];
	snprintf(title, sizeof(title), "%s: %s", info->name, plugin_name);
	kanso_x11_set_title(display, id, title);
	if (parent != None)
		XSetTransientForHint(display, id, parent);

	Atom protocols = XInternAtom(display, "WM_PROTOCOLS", False);
	Atom destroy = XInternAtom(display, "WM_DELETE_WINDOW", False);
	(void)protocols;
	XSetWMProtocols(display, id, &destroy, 1);

	kanso_x11_fill(display, id, panel_pixel(format), 0, 0, width, height);
	kanso_x11_map(display, id);

	{
		std::lock_guard<std::mutex> guard(gEditorsMu);
		EditorRecord record;
		record.format = format;
		record.parent = parent;
		gEditors[id] = record;
	}

	kanso_plugin_attach attach;
	fill_attach(format, id, parent, display, &attach);
	fprintf(stderr,
		"kanso plugin: effect editor %s \"%s\" window %lu parent %lu platform %s\n",
		info->name, plugin_name, static_cast<unsigned long>(id),
		static_cast<unsigned long>(parent),
		attach.platform != NULL ? attach.platform : "-");
	if (format == KANSO_PLUGIN_VST2) {
		fprintf(stderr,
			"kanso plugin: VST2 effEditOpen %d value=Display* ptr=Window %lu\n",
			attach.vst2_opcode_open, static_cast<unsigned long>(id));
	}
	return id;
}

int
kanso_plugin_editor_close(Display* display, Window editor)
{
	int rc = kanso_x11_destroy(display, editor);
	if (rc == Success) {
		std::lock_guard<std::mutex> guard(gEditorsMu);
		gEditors.erase(editor);
	}
	return rc;
}

int
kanso_plugin_attach_for(Display* display, Window editor,
	kanso_plugin_attach* out)
{
	if (display == NULL || out == NULL || editor == None)
		return 0;
	EditorRecord record;
	{
		std::lock_guard<std::mutex> guard(gEditorsMu);
		std::unordered_map<Window, EditorRecord>::iterator it
			= gEditors.find(editor);
		if (it == gEditors.end())
			return 0;
		record = it->second;
	}
	fill_attach(record.format, editor, record.parent, display, out);
	return 1;
}
