/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_SHELL_SETTINGS_H
#define KANSO_SHELL_SETTINGS_H


#include <SupportDefs.h>


// Deskbar and the File Manager keep their settings in memory and write them
// out themselves. The Settings window asks them with these messages. Both are
// answered with every setting, named as below. A set message holds only
// the ones to change.
const uint32 kMsgGetShellSettings = 'kShG';
const uint32 kMsgSetShellSettings = 'kShS';
const uint32 kMsgShellSettings = 'kShR';

// Deskbar
#define kShellAutoHide			"auto hide"				// bool
#define kShellAlwaysOnTop		"always on top"			// bool
#define kShellAutoRaise			"auto raise"			// bool
#define kShellSortPrograms		"sort programs"			// bool
#define kShellHideLabels		"hide labels"			// bool
#define kShellIconSize			"icon size"				// int32, pixels
#define kShellRecentDocuments	"recent documents"		// int32, 0 is off
#define kShellRecentFolders		"recent folders"		// int32, 0 is off
#define kShellRecentPrograms	"recent programs"		// int32, 0 is off

// File Manager
#define kShellDisksOnDesktop	"disks on desktop"		// bool
#define kShellSingleWindow		"single window"			// bool
#define kShellNavigator			"navigator"				// bool
#define kShellFullPath			"full path"				// bool
#define kShellFoldersFirst		"folders first"			// bool
#define kShellHideDotFiles		"hide dot files"		// bool
#define kShellThumbnails		"thumbnails"			// bool


#endif	// KANSO_SHELL_SETTINGS_H
