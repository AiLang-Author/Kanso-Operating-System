/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOCK_GATE_H
#define CLOCK_GATE_H


#include <time.h>

#include <SupportDefs.h>


// Sets the system clock and the hardware clock to seconds (UTC). The
// window runs as the signed-in account; PID 1 runs the account helper
// as root on \0kanso/init/accounts, and the helper accepts the clock
// command from the admin account only.
//
// B_OK: both clocks have the new time.
// B_PERMISSION_DENIED: the signed-in account is not the admin, or the
// time lies outside 2024-2099.
// B_ERROR: PID 1 is not listening.
status_t	set_clock_through_gate(time_t seconds);

// Sets the system time zone (/etc/localtime) to a tzdata name such as
// "Europe/Paris". Same rules and results as set_clock_through_gate().
status_t	set_zone_through_gate(const char* zoneID);

// Sets the layout of the login screen to a file of the Keymaps folder.
// Same rules and results.
status_t	set_login_keymap_through_gate(const char* name);


#endif	// CLOCK_GATE_H
