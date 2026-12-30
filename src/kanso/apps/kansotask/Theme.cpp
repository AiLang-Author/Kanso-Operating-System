/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "Theme.h"

#include <InterfaceDefs.h>

namespace {

rgb_color MakeColor(uint8 r, uint8 g, uint8 b, uint8 a = 255)
{
	rgb_color c = {r, g, b, a};
	return c;
}

rgb_color BlendColor(rgb_color a, rgb_color b, float t)
{
	rgb_color out;
	out.red = static_cast<uint8>(a.red + (b.red - a.red) * t);
	out.green = static_cast<uint8>(a.green + (b.green - a.green) * t);
	out.blue = static_cast<uint8>(a.blue + (b.blue - a.blue) * t);
	out.alpha = 255;
	return out;
}

} // namespace

const char* ThemeName(ThemeId id)
{
	switch (id) {
		case kThemeSystem: return "System Default";
		case kThemeDark:   return "Dark";
		case kThemeLight:  return "Light";
		case kThemeGreen:  return "Green Phosphor";
		case kThemeAmber:  return "Amber Phosphor";
		case kThemeBlue:   return "Blue Phosphor";
		case kThemeMono:   return "Monochrome";
		default:           return "System Default";
	}
}

const ThemePalette& GetThemePalette(ThemeId id, bool glowEnabled)
{
	static ThemePalette palette;
	palette.id = id;
	palette.name = ThemeName(id);
	palette.glow = glowEnabled;

	if (id == kThemeSystem) {
		rgb_color panel = ui_color(B_PANEL_BACKGROUND_COLOR);
		rgb_color docBg = ui_color(B_DOCUMENT_BACKGROUND_COLOR);
		rgb_color docFg = ui_color(B_DOCUMENT_TEXT_COLOR);
		rgb_color selBg = ui_color(B_CONTROL_HIGHLIGHT_COLOR);
		rgb_color selFg = ui_color(B_LIST_SELECTED_ITEM_TEXT_COLOR);
		bool dark = (panel.red + panel.green + panel.blue) < 384;

		palette.windowBg = panel;
		palette.sidebarBg = BlendColor(panel, docBg, 0.35f);
		palette.cardBg = docBg;
		palette.cardBorder = tint_color(panel, dark ? B_LIGHTEN_1_TINT : B_DARKEN_2_TINT);
		palette.graphBg = dark ? BlendColor(docBg, MakeColor(0, 0, 0), 0.35f)
			: BlendColor(docBg, MakeColor(240, 244, 248), 0.5f);
		palette.gridLine = tint_color(palette.graphBg, dark ? B_LIGHTEN_1_TINT : B_DARKEN_1_TINT);
		palette.textPrimary = docFg;
		palette.textSecondary = tint_color(docFg, dark ? B_DARKEN_1_TINT : B_LIGHTEN_1_TINT);
		palette.selectionBg = selBg;
		palette.selectionText = selFg;

		palette.cpuColor = MakeColor(64, 214, 92);
		palette.kernelColor = MakeColor(240, 96, 80);
		palette.memColor = MakeColor(186, 98, 255);
		palette.diskColor = MakeColor(86, 200, 120);
		palette.netColor = MakeColor(68, 156, 255);
		palette.energyColor = MakeColor(245, 205, 72);
		palette.tempColor = MakeColor(255, 168, 54);
		palette.ledOff = tint_color(palette.cardBg, dark ? B_LIGHTEN_1_TINT : B_DARKEN_1_TINT);
		return palette;
	}

	if (id == kThemeLight) {
		palette.windowBg = MakeColor(238, 240, 244);
		palette.sidebarBg = MakeColor(228, 232, 238);
		palette.cardBg = MakeColor(250, 251, 253);
		palette.cardBorder = MakeColor(204, 210, 220);
		palette.graphBg = MakeColor(244, 246, 250);
		palette.gridLine = MakeColor(222, 226, 234);
		palette.textPrimary = MakeColor(24, 28, 34);
		palette.textSecondary = MakeColor(102, 110, 124);
		palette.selectionBg = MakeColor(48, 116, 220);
		palette.selectionText = MakeColor(255, 255, 255);

		palette.cpuColor = MakeColor(28, 168, 68);
		palette.kernelColor = MakeColor(214, 62, 54);
		palette.memColor = MakeColor(142, 62, 214);
		palette.diskColor = MakeColor(36, 158, 92);
		palette.netColor = MakeColor(34, 120, 228);
		palette.energyColor = MakeColor(208, 148, 16);
		palette.tempColor = MakeColor(224, 108, 24);
		palette.ledOff = MakeColor(226, 230, 236);
		return palette;
	}

	if (id == kThemeGreen || id == kThemeAmber || id == kThemeBlue || id == kThemeMono) {
		rgb_color accent;
		rgb_color secondary;
		if (id == kThemeGreen) {
			palette.windowBg = MakeColor(10, 20, 12);
			palette.sidebarBg = MakeColor(14, 26, 16);
			palette.cardBg = MakeColor(14, 28, 17);
			palette.cardBorder = MakeColor(36, 78, 42);
			palette.graphBg = MakeColor(8, 18, 10);
			palette.gridLine = MakeColor(22, 48, 26);
			accent = MakeColor(96, 255, 116);
			secondary = MakeColor(54, 180, 74);
		} else if (id == kThemeAmber) {
			palette.windowBg = MakeColor(20, 14, 8);
			palette.sidebarBg = MakeColor(26, 18, 10);
			palette.cardBg = MakeColor(28, 20, 11);
			palette.cardBorder = MakeColor(82, 56, 22);
			palette.graphBg = MakeColor(16, 11, 6);
			palette.gridLine = MakeColor(48, 34, 14);
			accent = MakeColor(255, 188, 56);
			secondary = MakeColor(210, 128, 34);
		} else if (id == kThemeBlue) {
			palette.windowBg = MakeColor(10, 16, 26);
			palette.sidebarBg = MakeColor(13, 21, 34);
			palette.cardBg = MakeColor(15, 24, 38);
			palette.cardBorder = MakeColor(38, 66, 106);
			palette.graphBg = MakeColor(8, 13, 22);
			palette.gridLine = MakeColor(24, 42, 68);
			accent = MakeColor(88, 196, 255);
			secondary = MakeColor(58, 140, 224);
		} else {
			palette.windowBg = MakeColor(16, 16, 16);
			palette.sidebarBg = MakeColor(22, 22, 22);
			palette.cardBg = MakeColor(24, 24, 24);
			palette.cardBorder = MakeColor(66, 66, 66);
			palette.graphBg = MakeColor(12, 12, 12);
			palette.gridLine = MakeColor(38, 38, 38);
			accent = MakeColor(232, 232, 232);
			secondary = MakeColor(164, 164, 164);
		}

		palette.textPrimary = accent;
		palette.textSecondary = secondary;
		palette.selectionBg = BlendColor(palette.cardBg, accent, 0.25f);
		palette.selectionText = accent;
		palette.cpuColor = accent;
		palette.kernelColor = secondary;
		palette.memColor = accent;
		palette.diskColor = accent;
		palette.netColor = accent;
		palette.energyColor = accent;
		palette.tempColor = accent;
		palette.ledOff = BlendColor(palette.graphBg, accent, 0.12f);
		return palette;
	}

	// kThemeDark, the default
	palette.windowBg = MakeColor(18, 20, 26);
	palette.sidebarBg = MakeColor(22, 25, 34);
	palette.cardBg = MakeColor(24, 27, 36);
	palette.cardBorder = MakeColor(48, 54, 70);
	palette.graphBg = MakeColor(15, 17, 23);
	palette.gridLine = MakeColor(34, 38, 50);
	palette.textPrimary = MakeColor(234, 238, 246);
	palette.textSecondary = MakeColor(142, 150, 168);
	palette.selectionBg = MakeColor(42, 62, 102);
	palette.selectionText = MakeColor(245, 248, 255);

	palette.cpuColor = MakeColor(88, 236, 108);
	palette.kernelColor = MakeColor(244, 98, 86);
	palette.memColor = MakeColor(196, 108, 255);
	palette.diskColor = MakeColor(96, 214, 128);
	palette.netColor = MakeColor(74, 168, 255);
	palette.energyColor = MakeColor(250, 214, 78);
	palette.tempColor = MakeColor(255, 176, 60);
	palette.ledOff = MakeColor(34, 38, 48);
	return palette;
}
