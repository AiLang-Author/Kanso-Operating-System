/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_FORMAT_UTILS_H
#define KANSO_TASK_FORMAT_UTILS_H

#include <cstdint>
#include <cstdio>
#include <string>

inline std::string FormatBytes(uint64_t bytes)
{
	char buf[48];
	const double d = static_cast<double>(bytes);
	if (bytes < 1024ULL) {
		std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
	} else if (bytes < 1024ULL * 1024ULL) {
		std::snprintf(buf, sizeof(buf), "%.1f KB", d / 1024.0);
	} else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
		std::snprintf(buf, sizeof(buf), "%.1f MB", d / (1024.0 * 1024.0));
	} else if (bytes < 1024ULL * 1024ULL * 1024ULL * 1024ULL) {
		std::snprintf(buf, sizeof(buf), "%.2f GB", d / (1024.0 * 1024.0 * 1024.0));
	} else {
		std::snprintf(buf, sizeof(buf), "%.2f TB", d / (1024.0 * 1024.0 * 1024.0 * 1024.0));
	}
	return std::string(buf);
}

inline std::string FormatRate(double bytesPerSec)
{
	if (bytesPerSec < 1.0)
		return "0 KB/s";
	char buf[48];
	if (bytesPerSec < 1024.0 * 1024.0) {
		std::snprintf(buf, sizeof(buf), "%.1f KB/s", bytesPerSec / 1024.0);
	} else if (bytesPerSec < 1024.0 * 1024.0 * 1024.0) {
		std::snprintf(buf, sizeof(buf), "%.2f MB/s", bytesPerSec / (1024.0 * 1024.0));
	} else {
		std::snprintf(buf, sizeof(buf), "%.2f GB/s", bytesPerSec / (1024.0 * 1024.0 * 1024.0));
	}
	return std::string(buf);
}

inline std::string FormatUptime(uint64_t seconds)
{
	uint64_t days = seconds / 86400ULL;
	uint64_t hours = (seconds % 86400ULL) / 3600ULL;
	uint64_t mins = (seconds % 3600ULL) / 60ULL;
	uint64_t secs = seconds % 60ULL;
	char buf[64];
	if (days > 0) {
		std::snprintf(buf, sizeof(buf), "%llu:%02llu:%02llu:%02llu",
			static_cast<unsigned long long>(days),
			static_cast<unsigned long long>(hours),
			static_cast<unsigned long long>(mins),
			static_cast<unsigned long long>(secs));
	} else {
		std::snprintf(buf, sizeof(buf), "%02llu:%02llu:%02llu",
			static_cast<unsigned long long>(hours),
			static_cast<unsigned long long>(mins),
			static_cast<unsigned long long>(secs));
	}
	return std::string(buf);
}

#endif // KANSO_TASK_FORMAT_UTILS_H
