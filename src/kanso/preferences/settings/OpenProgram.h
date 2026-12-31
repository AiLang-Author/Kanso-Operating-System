/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_SETTINGS_OPEN_PROGRAM_H
#define KANSO_SETTINGS_OPEN_PROGRAM_H


#include "Setting.h"


// Opens another program's window, or brings the open one to the front.
status_t open_program(const char* signature);

// A button that does so.
Setting& add_program_button(Tab& tab, const char* label, const char* action,
	const char* signature, uint32 flags = 0);


#endif	// KANSO_SETTINGS_OPEN_PROGRAM_H
