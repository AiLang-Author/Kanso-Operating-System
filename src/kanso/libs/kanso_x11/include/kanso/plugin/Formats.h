#ifndef KANSO_PLUGIN_FORMATS_H
#define KANSO_PLUGIN_FORMATS_H

#include <X11/Xlib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Effect formats the host will load. An editor, when the format has
 * one, is an X toplevel. VST2, VST3, CLAP, and LV2 all receive that
 * window id. LADSPA is audio only. The shim turns the editor into a
 * floating Kanso window with the app_server tab. */

typedef enum {
	KANSO_PLUGIN_LADSPA = 1,
	KANSO_PLUGIN_LV2 = 2,
	KANSO_PLUGIN_CLAP = 3,
	KANSO_PLUGIN_VST3 = 4,
	KANSO_PLUGIN_VST2 = 5
} kanso_plugin_format;

typedef struct {
	kanso_plugin_format format;
	const char* name;
	int has_editor;
	int editor_is_x11;
	const char* attach;
} kanso_plugin_format_info;

const kanso_plugin_format_info* kanso_plugin_formats(int* count);

/* parent is the session window. The returned Window is what
 * effEditOpen, IPlugView::attached, clap_window, and suil receive. */
/* Public protocol values a host passes through. These are not an SDK. */
#define KANSO_VST2_EFF_EDIT_GET_RECT 13
#define KANSO_VST2_EFF_EDIT_OPEN     14
#define KANSO_VST2_EFF_EDIT_CLOSE    15
#define KANSO_VST2_EFF_EDIT_IDLE     19

/* IPlugView::attached(..., KANSO_VST3_PLATFORM_X11). */
#define KANSO_VST3_PLATFORM_X11 "X11EmbedWindowID"
/* clap_window.api. clap_window.x11 is the Window id. */
#define KANSO_CLAP_WINDOW_API_X11 "x11"
/* LV2 UI type. The host parent argument is the Window id. */
#define KANSO_LV2_UI_X11 "http://lv2plug.in/ns/extensions/ui#X11UI"

typedef struct {
	kanso_plugin_format format;
	Window window;
	Window transient_for;
	Display* display;
	const char* platform;
	/* VST2 dispatcher(opcode, 0, (intptr)display, (void*)window, 0).
	 * -1 when this format does not use that opcode. */
	int vst2_opcode_open;
	int vst2_opcode_close;
	int vst2_opcode_get_rect;
	int vst2_opcode_idle;
} kanso_plugin_attach;

Window kanso_plugin_editor_open(Display* display, Window parent,
	kanso_plugin_format format, const char* plugin_name,
	int x, int y, unsigned width, unsigned height);
int kanso_plugin_editor_close(Display* display, Window editor);
int kanso_plugin_attach_for(Display* display, Window editor,
	kanso_plugin_attach* out);

#ifdef __cplusplus
}
#endif

#endif
