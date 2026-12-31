/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "OpenProgram.h"

#include <Roster.h>


status_t
open_program(const char* signature)
{
	status_t status = be_roster->Launch(signature);
	if (status != B_ALREADY_RUNNING)
		return status;
	app_info info;
	status = be_roster->GetAppInfo(signature, &info);
	return status == B_OK ? be_roster->ActivateApp(info.team) : status;
}


Setting&
add_program_button(Tab& tab, const char* label, const char* action,
	const char* signature, uint32 flags)
{
	Setting& setting = tab.Add(kButton, label, flags);
	setting.action = action;
	setting.press = [signature](SettingsWindow*) {
		return open_program(signature);
	};
	return setting;
}
