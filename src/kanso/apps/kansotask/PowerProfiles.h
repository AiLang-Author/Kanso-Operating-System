/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_POWER_PROFILES_H
#define KANSO_TASK_POWER_PROFILES_H

#include <cstdint>
#include <string>

// What the power service (kanso-power --serve) says about this computer.
struct PowerState {
	bool available = false;
	std::string profile;	// "low", "balanced", "performance"; "" without speed control
	std::string idle;		// "deep", "shallow"; "" when there is no choice
	std::string governor;
	double minMHz = 0.0;
	double maxMHz = 0.0;
	std::string error;		// why the last change was refused
};

// Sends one request ("get", "profile low", "idle deep") and reads the
// settings. Waits for the service: call it from a worker thread.
PowerState AskPowerService(const std::string& request);

#endif // KANSO_TASK_POWER_PROFILES_H
