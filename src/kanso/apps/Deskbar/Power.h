#pragma once

#include <SupportDefs.h>


// Ask pid 1 to power off or restart. error receives the reply text.
status_t DeskbarPower(bool reboot, char* error, size_t errorLen);

// 1 when this machine can suspend or hibernate. error says why not.
status_t DeskbarCanSleep(bool hibernate, char* error, size_t errorLen);

// Write mem or disk to /sys/power/state. Returns after wake, or the error.
status_t DeskbarSleep(bool hibernate, char* error, size_t errorLen);

// Shows the lock screen with an empty name, for another account to sign
// in. This desktop stays, frozen, until its owner signs in again.
status_t DeskbarSwitchUser(char* error, size_t errorLen);

// Ends the session on the glass. Its programs stop and its disks unmount.
status_t DeskbarSignOut(char* error, size_t errorLen);
