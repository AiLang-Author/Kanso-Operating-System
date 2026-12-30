/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_THEME_H
#define KANSO_TASK_THEME_H

#include <GraphicsDefs.h>

enum ThemeId {
	kThemeSystem = 0,
	kThemeDark,
	kThemeLight,
	kThemeGreen,
	kThemeAmber,
	kThemeBlue,
	kThemeMono,
	kThemeCount
};

struct ThemePalette {
	ThemeId id;
	const char* name;
	bool glow;

	rgb_color windowBg;
	rgb_color sidebarBg;
	rgb_color cardBg;
	rgb_color cardBorder;
	rgb_color graphBg;
	rgb_color gridLine;
	rgb_color textPrimary;
	rgb_color textSecondary;
	rgb_color selectionBg;
	rgb_color selectionText;

	rgb_color cpuColor;
	rgb_color kernelColor;
	rgb_color memColor;
	rgb_color diskColor;
	rgb_color netColor;
	rgb_color energyColor;
	rgb_color tempColor;
	rgb_color ledOff;
};

const ThemePalette& GetThemePalette(ThemeId id, bool glowEnabled);
const char* ThemeName(ThemeId id);

#endif // KANSO_TASK_THEME_H
