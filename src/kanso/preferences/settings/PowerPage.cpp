/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <mutex>

#include <Catalog.h>
#include <Deskbar.h>
#include <Roster.h>

#include "PowerProfiles.h"
#include "Setting.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "PowerPage"


struct PowerShared {
	std::mutex	lock;
	PowerState	state;
	bool		read = false;
};


typedef std::shared_ptr<PowerShared> PowerRef;


static status_t
ask(const PowerRef& shared, const std::string& request)
{
	PowerState state = AskPowerService(request);
	std::lock_guard<std::mutex> guard(shared->lock);
	bool refused = !state.error.empty();
	if (state.available || !refused)
		shared->state = state;
	shared->read = true;
	return refused ? B_NOT_ALLOWED : B_OK;
}


Page
make_power_page()
{
	Page page;
	page.id = "power";
	page.name = B_TRANSLATE("Power");

	Tab& tab = page.Add("power", B_TRANSLATE("Power"));
	PowerRef shared = std::make_shared<PowerShared>();
	tab.refresh = 5000000;
	tab.load = [shared]() -> std::function<void()> {
		ask(shared, "get");
		return std::function<void()>();
	};

	Setting& profile = tab.Add(kPick, B_TRANSLATE("Profile"), kSlow);
	profile.choices = []() {
		return choices_of({"low", B_TRANSLATE("Low power"),
			"balanced", B_TRANSLATE("Balanced"),
			"performance", B_TRANSLATE("Performance")});
	};
	profile.get = [shared]() {
		std::lock_guard<std::mutex> guard(shared->lock);
		return BString(shared->state.profile.c_str());
	};
	profile.set = [shared](const BString& value) {
		return ask(shared, std::string("profile ") + value.String());
	};
	profile.blocked = [shared]() {
		std::lock_guard<std::mutex> guard(shared->lock);
		return BString(shared->read && shared->state.profile.empty()
			? B_TRANSLATE("This PC has no speed control") : "");
	};

	Setting& idle = tab.Add(kCheck, B_TRANSLATE("Deep idle"),
		kAdvanced | kSlow);
	idle.standard = "on";
	idle.get = [shared]() {
		std::lock_guard<std::mutex> guard(shared->lock);
		return shared->state.idle.empty() ? BString()
			: on_off(shared->state.idle == "deep");
	};
	idle.set = [shared](const BString& value) {
		return ask(shared, value == "on" ? "idle deep" : "idle shallow");
	};
	idle.blocked = [shared]() {
		std::lock_guard<std::mutex> guard(shared->lock);
		return BString(shared->read && shared->state.idle.empty()
			? B_TRANSLATE("This PC has no choice here") : "");
	};

	Setting& tray = tab.Add(kCheck,
		B_TRANSLATE("Show power status in Deskbar"));
	tray.get = []() { return on_off(BDeskbar().HasItem("PowerStatus")); };
	tray.set = [](const BString& value) -> status_t {
		if (value != "on")
			return BDeskbar().RemoveItem("PowerStatus");
		const char* argument = "--deskbar";
		status_t status = be_roster->Launch(
			"application/x-vnd.Kanso-PowerStatus", 1, &argument);
		return status == B_ALREADY_RUNNING ? B_OK : status;
	};
	return page;
}
