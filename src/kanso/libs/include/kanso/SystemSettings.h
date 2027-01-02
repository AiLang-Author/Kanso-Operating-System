/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 *
 * Machine and account settings for root services. The process execs
 * /usr/lib/kanso/kanso-settings (or KANSO_SETTINGS_BIN) and passes the
 * value on that program's stdin. A missing row and a database error are
 * different results. Values are at most 16 KB.
 */
#ifndef KANSO_SYSTEM_SETTINGS_H
#define KANSO_SYSTEM_SETTINGS_H


#include <string>
#include <vector>


namespace kanso {

enum class SettingsAnswer {
	kValue,
	kNone,
	kError
};


class SystemSettings {
public:
	static	SettingsAnswer		Get(const char* owner, const char* app,
									const char* name, std::string* value,
									std::string* error);
	static	SettingsAnswer		Put(const char* owner, const char* app,
									const char* name, bool secret,
									const std::string& value,
									std::string* error);
	static	SettingsAnswer		Delete(const char* owner, const char* app,
									const char* name, std::string* error);
	static	SettingsAnswer		List(const char* owner, const char* app,
									std::vector<std::string>* names,
									std::string* error);
	// The Wi-Fi networks an adapter saw last, as wpa_supplicant lists them:
	// station, channel, signal, security and name, with tabs between. A new
	// list takes the place of the old one.
	static	SettingsAnswer		WifiSeen(const char* adapter,
									std::vector<std::string>* lines,
									std::string* error);
	static	SettingsAnswer		SetWifiSeen(const char* adapter,
									const std::string& lines,
									std::string* error);
	// One "uid 0|1 name" per login account, 1 for the administrator.
	static	SettingsAnswer		Accounts(std::vector<std::string>* lines,
									std::string* error);
};

}  // namespace kanso


#endif
