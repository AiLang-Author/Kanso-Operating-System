/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <net/if.h>
#include <stdio.h>
#include <string.h>

#include <Button.h>
#include <Catalog.h>
#include <CheckBox.h>
#include <Deskbar.h>
#include <LayoutBuilder.h>
#include <Message.h>
#include <NetServer.h>
#include <NetworkDevice.h>
#include <NetworkInterface.h>
#include <NetworkRoster.h>
#include <NetworkSettings.h>
#include <Roster.h>
#include <StringList.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include "ListPane.h"
#include "Setting.h"
#include "SettingsWindow.h"
#include "WifiJoin.h"
#include "linux/NetServerClient.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "NetworkPage"


using namespace BNetworkKit;


static const uint32 kMsgConnect = 'conn';
static const uint32 kMsgDisconnect = 'disc';
static const uint32 kMsgForget = 'frgt';
static const uint32 kMsgShare = 'shar';
static const uint32 kMsgHidden = 'hidn';
static const uint32 kMsgShowPassword = 'shpw';

static const char* const kStatusSignature
	= "application/x-vnd.Kanso-NetworkStatus";
static const bigtime_t kScanEvery = 15000000;


struct Adapter {
	BString	name;
	bool	wireless = false;
};


struct Network {
	BString	name;
	int		bars = 0;
	bool	secure = false;
	BString	security;
};


// A network that connects without a question.
struct Saved {
	bool	own = false;		// or the administrator's
	bool	shared = false;
};


// Who may use which network, as net_server sees it. Its words count: this
// page only shows them.
struct Policy {
	bool	known = false;
	bool	admin = false;
	bool	locked = false;
	bool	shareNew = true;
	bool	mayJoin = false;
	int		waiting = 0;		// adapters the administrator has not approved
};


struct WifiState {
	BString					device;
	BString					connected;
	std::vector<Network>	networks;
	std::map<BString, Saved> saved;
	Policy					policy;
	bool					read = false;
	bigtime_t				lastScan = 0;	// the loader thread's alone
};


// What the address tab shows. Changing it waits for net_server, so it
// happens off the window: the lock covers both sides.
struct Addresses {
	std::mutex				lock;
	std::vector<Adapter>	adapters;
	BString					adapter;
	BString					mode;		// "auto", "manual", "off"
	BString					address;
	BString					mask;
	BString					gateway;
	BString					servers;
	bool					link = false;
	// "Manual" was picked with no address in use to start from. Nothing is
	// stored until there is one.
	bool					waiting = false;
	bool					manualDns = false;
	BString					dns;		// with spaces between
	BString					domain;
	bool					dnsWaiting = false;
};


static status_t
ask_net_server(BMessage& message, BMessage& reply)
{
	status_t status = kanso::SendToNetServer(message, &reply);
	if (status == B_OK && reply.FindInt32("status", &status) != B_OK)
		status = B_ERROR;
	return status;
}


static Policy
read_policy()
{
	Policy policy;
	BMessage message(kMsgGetNetworkPolicy);
	BMessage reply;
	if (ask_net_server(message, reply) != B_OK)
		return policy;
	policy.known = reply.GetBool("known", false);
	policy.admin = reply.GetBool("admin", false);
	policy.locked = reply.GetBool("locked", true);
	policy.shareNew = reply.GetBool("share_new", true);
	policy.mayJoin = reply.GetBool("may_join", false);
	while (reply.HasString("waiting", policy.waiting))
		policy.waiting++;
	return policy;
}


static status_t
set_policy(const char* field, bool on, const char* network = NULL)
{
	BMessage message(kMsgSetNetworkPolicy);
	message.AddBool(field, on);
	if (network != NULL)
		message.AddString("network", network);
	BMessage reply;
	return ask_net_server(message, reply);
}


static std::map<BString, Saved>
read_saved()
{
	std::map<BString, Saved> all;
	for (int32 index = 0;; index++) {
		BMessage message(kMsgGetPersistentNetwork);
		message.AddInt32("index", index);
		BMessage reply;
		BMessage network;
		if (ask_net_server(message, reply) != B_OK
			|| reply.FindMessage("network", &network) != B_OK) {
			return all;
		}
		Saved saved;
		saved.own = network.GetBool("own", false);
		saved.shared = network.GetBool("shared", false);
		all[network.GetString("name", "")] = saved;
	}
}


static std::vector<Adapter>
find_adapters()
{
	std::vector<Adapter> adapters;
	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		if ((interface.Flags() & IFF_LOOPBACK) != 0)
			continue;
		BNetworkDevice device(interface.Name());
		Adapter adapter;
		adapter.name = interface.Name();
		adapter.wireless = device.IsWireless();
		if (adapter.wireless || device.IsEthernet())
			adapters.push_back(adapter);
	}
	// The wired one first, as in the accepted design.
	std::stable_sort(adapters.begin(), adapters.end(),
		[](const Adapter& a, const Adapter& b) {
			return !a.wireless && b.wireless;
		});
	return adapters;
}


/*!	The kit hands on the level in dBm without its sign: 40 is a strong
	signal, 90 hardly one.
*/
static int
bars_from_level(uint8 level)
{
	if (level <= 55)
		return 4;
	if (level <= 67)
		return 3;
	if (level <= 78)
		return 2;
	return 1;
}


static const char*
bars_in_words(int bars)
{
	switch (bars) {
		case 4:
			return B_TRANSLATE("Strong signal");
		case 3:
			return B_TRANSLATE("Good signal");
		case 2:
			return B_TRANSLATE("Fair signal");
		default:
			return B_TRANSLATE("Weak signal");
	}
}


static const char*
security_in_words(const wireless_network& network)
{
	switch (network.authentication_mode) {
		case B_NETWORK_AUTHENTICATION_WEP:
			return "WEP";
		case B_NETWORK_AUTHENTICATION_WPA:
			return "WPA";
		case B_NETWORK_AUTHENTICATION_WPA2:
			// wpa_supplicant writes "WPA2" for WPA3 networks as well. Those
			// have neither of the older key exchanges.
			return network.key_mode == B_KEY_MODE_NONE ? "WPA3" : "WPA2";
		default:
			return "";
	}
}


static WifiState
read_wifi(bigtime_t lastScan)
{
	WifiState state;
	state.read = true;
	state.lastScan = lastScan;
	for (const Adapter& adapter : find_adapters()) {
		if (adapter.wireless) {
			state.device = adapter.name;
			break;
		}
	}
	if (state.device.IsEmpty())
		return state;

	state.policy = read_policy();
	state.saved = read_saved();
	BNetworkDevice device(state.device);
	if (system_time() - lastScan > kScanEvery) {
		device.Scan(false, false);
		state.lastScan = system_time();
	}
	wireless_network joined;
	uint32 cookie = 0;
	if (device.GetNextAssociatedNetwork(cookie, joined) == B_OK)
		state.connected = joined.name;

	wireless_network* list = NULL;
	uint32 count = 0;
	device.GetNetworks(list, count);
	for (uint32 i = 0; i < count; i++) {
		if (list[i].name[0] == '\0')
			continue;
		Network network;
		network.name = list[i].name;
		network.bars = bars_from_level(list[i].signal_strength);
		network.secure = (list[i].flags & B_NETWORK_IS_ENCRYPTED) != 0;
		network.security = security_in_words(list[i]);
		// A network with several stations is one network to a person.
		bool known = false;
		for (Network& other : state.networks) {
			if (other.name == network.name) {
				other.bars = std::max(other.bars, network.bars);
				known = true;
			}
		}
		if (!known)
			state.networks.push_back(network);
	}
	delete[] list;
	std::sort(state.networks.begin(), state.networks.end(),
		[&state](const Network& a, const Network& b) {
			bool first = a.name == state.connected;
			bool second = b.name == state.connected;
			if (first != second)
				return first;
			if (a.bars != b.bars)
				return a.bars > b.bars;
			return a.name.ICompare(b.name) < 0;
		});
	return state;
}


// Asks for the name and password of a network that does not show itself.
class HiddenNetworkWindow : public BWindow {
public:
	HiddenNetworkWindow(SettingsWindow* parent, const char* device)
		:
		BWindow(BRect(0, 0, 1, 1), B_TRANSLATE("Hidden network"),
			B_TITLED_WINDOW_LOOK, B_MODAL_APP_WINDOW_FEEL,
			B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS
				| B_CLOSE_ON_ESCAPE),
		fParent(parent),
		fDevice(device)
	{
		fName = new BTextControl("name", B_TRANSLATE("Network name:"), "",
			NULL);
		fPassword = new BTextControl("password", B_TRANSLATE("Password:"),
			"", NULL);
		fPassword->TextView()->HideTyping(true);
		fShow = new BCheckBox("show", B_TRANSLATE("Show password"),
			new BMessage(kMsgShowPassword));
		BButton* connect = new BButton("connect", B_TRANSLATE("Connect"),
			new BMessage(kMsgConnect));
		BLayoutBuilder::Group<>(this, B_VERTICAL)
			.SetInsets(B_USE_WINDOW_SPACING)
			.AddGrid()
				.AddTextControl(fName, 0, 0)
				.AddTextControl(fPassword, 0, 1)
				.Add(fShow, 1, 2)
			.End()
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(new BButton("cancel", B_TRANSLATE("Cancel"),
					new BMessage(B_QUIT_REQUESTED)))
				.Add(connect)
			.End();
		SetDefaultButton(connect);
		fName->MakeFocus(true);
		CenterIn(parent->Frame());
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgShowPassword:
				fPassword->TextView()->HideTyping(
					fShow->Value() == B_CONTROL_OFF);
				break;
			case kMsgConnect:
			{
				BString name(fName->Text());
				BString password(fPassword->Text());
				if (name.IsEmpty())
					break;
				SettingsWindow* parent = fParent;
				BString device(fDevice);
				if (parent->LockWithTimeout(1000000) == B_OK) {
					parent->SetStatus(B_TRANSLATE("Connecting"
						B_UTF8_ELLIPSIS));
					parent->RunAside([=]() -> Worker::Done {
						status_t status = BNetworkDevice(device).JoinNetwork(
							name, password.IsEmpty() ? NULL
								: password.String());
						return [=]() {
							parent->SetStatus(status == B_OK
								? B_TRANSLATE("Connected.")
								: status == B_PERMISSION_DENIED
									? B_TRANSLATE("The password was not "
										"accepted.")
								: status == B_BUSY
									? B_TRANSLATE("The PC is still connecting "
										"to another network.")
									: B_TRANSLATE("Could not join the "
										"network."));
						};
					});
					parent->Unlock();
				}
				PostMessage(B_QUIT_REQUESTED);
				break;
			}
			default:
				BWindow::MessageReceived(message);
		}
	}

private:
	SettingsWindow*	fParent;
	BString			fDevice;
	BTextControl*	fName;
	BTextControl*	fPassword;
	BCheckBox*		fShow;
};


class WifiPane : public ListPane {
public:
	WifiPane(SettingsWindow* window, const std::shared_ptr<WifiState>& state)
		:
		ListPane(window),
		fState(state)
	{
		fConnect = AddButton(B_TRANSLATE("Connect"), kMsgConnect);
		fDisconnect = AddButton(B_TRANSLATE("Disconnect"), kMsgDisconnect);
		fForget = AddButton(B_TRANSLATE("Forget"), kMsgForget);
		fHidden = AddButton(B_TRANSLATE("Join by name" B_UTF8_ELLIPSIS),
			kMsgHidden);
		fShare = new BCheckBox("share",
			B_TRANSLATE("Other accounts may use this network"),
			new BMessage(kMsgShare));
		fWhy = new BStringView("why", "");
		AddBelow(fShare);
		AddBelow(fWhy);
	}

	virtual void AttachedToWindow()
	{
		ListPane::AttachedToWindow();
		fShare->SetTarget(this);
	}

	virtual void Refresh()
	{
		std::vector<Entry> entries;
		for (const Network& network : fState->networks) {
			Entry entry;
			entry.key = network.name;
			entry.title = network.name;
			entry.bars = network.bars;
			entry.secure = network.secure;
			auto saved = fState->saved.find(network.name);
			if (network.name == fState->connected)
				entry.detail << B_TRANSLATE("Connected") << ". ";
			else if (saved != fState->saved.end()) {
				entry.detail << (saved->second.own ? B_TRANSLATE("Saved")
					: B_TRANSLATE("Saved by the administrator")) << ". ";
			}
			entry.detail << bars_in_words(network.bars) << ", ";
			if (network.secure)
				entry.detail << network.security;
			else
				entry.detail << B_TRANSLATE("open network, no password");
			entries.push_back(entry);
		}
		// A saved network can be forgotten wherever the PC is.
		for (const auto& saved : fState->saved) {
			bool seen = false;
			for (const Network& network : fState->networks)
				seen = seen || network.name == saved.first;
			if (seen || !saved.second.own)
				continue;
			Entry entry;
			entry.key = saved.first;
			entry.title = saved.first;
			entry.bars = 0;
			entry.secure = true;
			entry.detail = B_TRANSLATE("Saved. Not in reach");
			entries.push_back(entry);
		}
		SetEntries(entries, !fState->read
			? B_TRANSLATE("Looking for networks" B_UTF8_ELLIPSIS)
			: fState->device.IsEmpty()
				? B_TRANSLATE("This PC has no Wi-Fi adapter.")
				: B_TRANSLATE("No network in reach."));
	}

	virtual void MessageReceived(BMessage* message)
	{
		const Entry* selected = Selected();
		BString device(fState->device);
		switch (message->what) {
			case kMsgConnect:
			{
				if (selected == NULL)
					break;
				BString name(selected->key);
				fWindow->SetStatus(B_TRANSLATE("Connecting" B_UTF8_ELLIPSIS));
				SettingsWindow* window = fWindow;
				window->RunAside([=]() -> Worker::Done {
					// Asks for the password and says what went wrong.
					status_t status = JoinWirelessFromMenu(device, name,
						BNetworkAddress());
					return [=]() {
						window->SetStatus(status == B_OK
							? B_TRANSLATE("Connected.")
							: B_TRANSLATE("Not connected."));
					};
				});
				break;
			}
			case kMsgDisconnect:
			{
				BString name(fState->connected);
				SettingsWindow* window = fWindow;
				window->RunAside([=]() -> Worker::Done {
					status_t status = BNetworkDevice(device).LeaveNetwork(
						name);
					return [=]() {
						window->SetStatus(status == B_OK
							? B_TRANSLATE("Disconnected.")
							: strerror(status));
					};
				});
				break;
			}
			case kMsgForget:
			{
				if (selected == NULL)
					break;
				BString name(selected->key);
				_RunAside(B_TRANSLATE("Forgotten."), [name]() {
					return BNetworkRoster::Default().RemovePersistentNetwork(
						name);
				});
				break;
			}
			case kMsgShare:
			{
				if (selected == NULL)
					break;
				BString name(selected->key);
				bool on = fShare->Value() == B_CONTROL_ON;
				// At once, so the next reading of an older state does not
				// flip it back under the mouse.
				fState->saved[name].shared = on;
				_RunAside(on ? B_TRANSLATE("Other accounts may use it.")
					: B_TRANSLATE("Only you can use it."), [name, on]() {
					return set_policy("shared", on, name);
				});
				break;
			}
			case kMsgHidden:
				(new HiddenNetworkWindow(fWindow, device))->Show();
				break;
			default:
				ListPane::MessageReceived(message);
		}
	}

protected:
	virtual void SelectionChanged()
	{
		const Entry* selected = Selected();
		const Policy& policy = fState->policy;
		auto saved = selected == NULL ? fState->saved.end()
			: fState->saved.find(selected->key);
		bool known = saved != fState->saved.end();
		bool own = known && saved->second.own;
		fConnect->SetEnabled(selected != NULL
			&& selected->key != fState->connected
			&& (known || policy.mayJoin));
		fDisconnect->SetEnabled(!fState->connected.IsEmpty());
		fForget->SetEnabled(own);
		fHidden->SetEnabled(!fState->device.IsEmpty() && policy.mayJoin);

		// Only the administrator's networks are handed down.
		if (policy.admin == fShare->IsHidden(fShare))
			policy.admin ? fShare->Show() : fShare->Hide();
		fShare->SetEnabled(own);
		fShare->SetValue(own && saved->second.shared ? B_CONTROL_ON
			: B_CONTROL_OFF);

		const char* why = "";
		if (fState->read && !fState->device.IsEmpty()) {
			if (!policy.known)
				why = B_TRANSLATE("The saved networks can't be read now.");
			else if (!policy.mayJoin) {
				why = B_TRANSLATE("The administrator chose the networks for "
					"this PC.");
			} else if (own && saved->second.shared && !selected->secure) {
				why = B_TRANSLATE("Anybody can set up an open network with "
					"this name.");
			}
		}
		if (strcmp(fWhy->Text(), why) != 0)
			fWhy->SetText(why);
	}

private:
	void _RunAside(const char* done, std::function<status_t()> work)
	{
		SettingsWindow* window = fWindow;
		BString text(done);
		window->RunAside([=]() -> Worker::Done {
			status_t status = work();
			return [=]() {
				window->SetStatus(status == B_OK ? text.String()
					: strerror(status));
			};
		});
	}

	std::shared_ptr<WifiState>	fState;
	BButton*					fConnect;
	BButton*					fDisconnect;
	BButton*					fHidden;
	BButton*					fForget;
	BCheckBox*					fShare;
	BStringView*				fWhy;
};


static status_t
show_in_deskbar(bool show)
{
	if (!show)
		return BDeskbar().RemoveItem("NetworkStatus");
	const char* argument = "--deskbar";
	status_t status = be_roster->Launch(kStatusSignature, 1, &argument);
	return status == B_ALREADY_RUNNING ? B_OK : status;
}


/*!	The name servers in use. net_server writes this file. */
static BString
read_name_servers()
{
	BString servers;
	FILE* file = fopen("/etc/resolv.conf", "r");
	if (file == NULL)
		return servers;
	char line[256];
	while (fgets(line, sizeof(line), file) != NULL) {
		char server[128];
		if (sscanf(line, "nameserver %127s", server) == 1) {
			if (!servers.IsEmpty())
				servers << ", ";
			servers << server;
		}
	}
	fclose(file);
	return servers;
}


static void
read_addresses(Addresses& state)
{
	std::vector<Adapter> adapters = find_adapters();
	BString adapter;
	{
		std::lock_guard<std::mutex> guard(state.lock);
		adapter = state.adapter;
	}
	bool known = false;
	for (const Adapter& one : adapters)
		known = known || one.name == adapter;
	if (!known)
		adapter = adapters.empty() ? "" : adapters[0].name.String();

	BString mode;
	BString address;
	BString mask;
	BString gateway;
	BString dns;
	BString domain;
	bool link = false;
	if (!adapter.IsEmpty()) {
		BNetworkInterface interface(adapter);
		link = (interface.Flags() & IFF_RUNNING) != 0;

		BNetworkSettings stored;
		BMessage message;
		mode = "auto";
		if (stored.GetInterface(adapter, message) == B_OK
			&& !message.IsEmpty()) {
			const char* server = NULL;
			for (int32 i = 0; message.FindString("nameserver", i, &server)
					== B_OK; i++)
				dns << (i > 0 ? " " : "") << server;
			domain = message.GetString("domain", "");
			BNetworkInterfaceSettings settings(message);
			if (!settings.IsAutoConfigure(AF_INET)) {
				int32 index = settings.FindFirstAddress(AF_INET);
				mode = "off";
				if (index >= 0
					&& !settings.AddressAt(index).Address().IsEmpty()) {
					const BNetworkInterfaceAddressSettings& fixed
						= settings.AddressAt(index);
					mode = "manual";
					address = fixed.Address().ToString();
					mask = fixed.Mask().ToString();
					gateway = fixed.Gateway().ToString();
				}
			}
		}
		if (mode == "auto") {
			BNetworkInterfaceAddress current;
			int32 index = interface.FindFirstAddress(AF_INET);
			if (index >= 0 && interface.GetAddressAt(index, current) == B_OK) {
				address = current.Address().ToString();
				mask = current.Mask().ToString();
			}
			BNetworkAddress route;
			if (interface.GetDefaultGateway(AF_INET, route) == B_OK)
				gateway = route.ToString();
		}
	}
	BString servers = read_name_servers();

	std::lock_guard<std::mutex> guard(state.lock);
	state.adapters = adapters;
	// Another adapter was picked while this one was read: read again later.
	if (!state.adapter.IsEmpty() && known && state.adapter != adapter)
		return;
	state.servers = servers;
	state.link = link;
	if (!state.dnsWaiting || state.adapter != adapter) {
		state.dnsWaiting = false;
		state.manualDns = !dns.IsEmpty();
		state.dns = dns;
		state.domain = domain;
	}
	if (state.waiting && state.adapter == adapter)
		return;
	state.waiting = false;
	state.adapter = adapter;
	state.mode = mode;
	state.address = address;
	state.mask = mask;
	state.gateway = gateway;
}


static bool
parse_ip4(const BString& text, BNetworkAddress& address)
{
	BString trimmed(text);
	trimmed.Trim();
	return !trimmed.IsEmpty() && address.SetTo(AF_INET, trimmed.String(),
		(uint16)0, B_NO_ADDRESS_RESOLUTION) == B_OK;
}


/*!	Hands the address settings to net_server, which keeps and applies them.
*/
static status_t
store_addresses(const BString& adapter, const BString& mode,
	const BString& address, const BString& mask, const BString& gateway)
{
	if (adapter.IsEmpty())
		return B_BAD_VALUE;

	BNetworkSettings stored;
	BMessage message;
	stored.GetInterface(adapter, message);
	BNetworkInterfaceSettings settings(message);
	settings.SetName(adapter);

	BNetworkInterfaceAddressSettings wanted;
	wanted.SetFamily(AF_INET);
	wanted.SetAutoConfigure(mode == "auto");
	if (mode == "manual") {
		if (!parse_ip4(address, wanted.Address())
			|| !parse_ip4(mask, wanted.Mask())) {
			return B_BAD_VALUE;
		}
		// A network without a way out needs no gateway.
		BString route(gateway);
		route.Trim();
		if (!route.IsEmpty() && !parse_ip4(route, wanted.Gateway()))
			return B_BAD_VALUE;
	}

	int32 index = settings.FindFirstAddress(AF_INET);
	if (index < 0)
		index = settings.FindFirstAddress(AF_UNSPEC);
	if (index >= 0 && index < settings.CountAddresses())
		settings.AddressAt(index) = wanted;
	else
		settings.AddAddress(wanted);

	BMessage result;
	status_t status = settings.GetMessage(result);
	if (status != B_OK)
		return status;
	return BNetworkRoster::Default().SetInterfaceSettings(result);
}


/*!	The name servers of an adapter, for every account. Without any it uses
	those of the network.
*/
static status_t
store_name_servers(const BString& adapter, const BString& servers,
	const BString& domain)
{
	BMessage message(kMsgSetNameServers);
	message.AddString("device", adapter);
	BString text(servers);
	text.ReplaceSet(",;\t", " ");
	BStringList list;
	text.Split(" ", true, list);
	for (int32 i = 0; i < list.CountStrings(); i++)
		message.AddString("nameserver", list.StringAt(i));
	BString name(domain);
	name.Trim();
	message.AddString("domain", list.IsEmpty() ? BString() : name);
	BMessage reply;
	return ask_net_server(message, reply);
}


typedef std::shared_ptr<Addresses> AddressesRef;


static void
add_dns_field(Tab& tab, const char* label, const AddressesRef& state,
	BString Addresses::* field)
{
	Setting& setting = tab.Add(kText, label, kAdmin | kSlow);
	setting.visible = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->manualDns;
	};
	setting.get = [state, field]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return BString((*state).*field);
	};
	setting.set = [state, field](const BString& value) -> status_t {
		BString adapter, dns, domain;
		{
			std::lock_guard<std::mutex> guard(state->lock);
			adapter = state->adapter;
			dns = field == &Addresses::dns ? value : state->dns;
			domain = field == &Addresses::domain ? value : state->domain;
		}
		// An empty list would mean automatic. That is the choice above.
		BString trimmed(dns);
		trimmed.Trim();
		if (trimmed.IsEmpty())
			return B_BAD_VALUE;
		status_t status = store_name_servers(adapter, dns, domain);
		if (status == B_OK) {
			std::lock_guard<std::mutex> guard(state->lock);
			if (state->adapter == adapter) {
				(*state).*field = value;
				state->dnsWaiting = false;
			}
		}
		return status;
	};
}


static void
add_field(Tab& tab, const char* label, const AddressesRef& state,
	BString Addresses::* field)
{
	Setting& setting = tab.Add(kText, label, kAdmin | kSlow);
	setting.visible = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->mode == "manual";
	};
	setting.get = [state, field]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return BString((*state).*field);
	};
	setting.set = [state, field](const BString& value) -> status_t {
		BString adapter, address, mask, gateway;
		{
			std::lock_guard<std::mutex> guard(state->lock);
			adapter = state->adapter;
			address = field == &Addresses::address ? value : state->address;
			mask = field == &Addresses::mask ? value : state->mask;
			gateway = field == &Addresses::gateway ? value : state->gateway;
		}
		status_t status = store_addresses(adapter, "manual", address, mask,
			gateway);
		if (status == B_OK) {
			std::lock_guard<std::mutex> guard(state->lock);
			if (state->adapter == adapter) {
				(*state).*field = value;
				state->waiting = false;
			}
		}
		return status;
	};
}


Page
make_network_page()
{
	Page page;
	page.id = "network";
	page.name = B_TRANSLATE("Network");

	{
		Tab& tab = page.Add("wifi", B_TRANSLATE("Wi-Fi"));
		std::shared_ptr<WifiState> state = std::make_shared<WifiState>();
		std::shared_ptr<bigtime_t> scanned = std::make_shared<bigtime_t>(0);
		tab.refresh = 5000000;
		tab.load = [state, scanned]() -> std::function<void()> {
			WifiState now = read_wifi(*scanned);
			*scanned = now.lastScan;
			return [state, now]() { *state = now; };
		};
		tab.Add(kView, B_TRANSLATE("Wi-Fi networks")).make
			= [state](SettingsWindow* window) -> BView* {
				return new WifiPane(window, state);
			};

		Setting& share = tab.Add(kCheck,
			B_TRANSLATE("Share new networks with other accounts"),
			kAdmin | kSlow);
		share.get = [state]() {
			return state->policy.known ? on_off(state->policy.shareNew)
				: BString();
		};
		share.set = [state](const BString& value) -> status_t {
			return set_policy("share_new", value == "on");
		};
		share.standard = "on";

		Setting& tray = tab.Add(kCheck,
			B_TRANSLATE("Show network status in Deskbar"));
		tray.get = []() {
			return on_off(BDeskbar().HasItem("NetworkStatus"));
		};
		tray.set = [](const BString& value) {
			return show_in_deskbar(value == "on");
		};
	}

	{
		Tab& tab = page.Add("address", B_TRANSLATE("Address and DNS"));
		AddressesRef state = std::make_shared<Addresses>();
		tab.refresh = 3000000;
		tab.load = [state]() -> std::function<void()> {
			read_addresses(*state);
			return std::function<void()>();
		};

		Setting& adapter = tab.Add(kPick, B_TRANSLATE("Adapter"), kSelector);
		adapter.choices = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			int32 wired = 0;
			int32 wireless = 0;
			for (const Adapter& one : state->adapters)
				one.wireless ? wireless++ : wired++;
			std::vector<Choice> list;
			for (const Adapter& one : state->adapters) {
				Choice choice;
				choice.value = one.name;
				choice.label = one.wireless ? B_TRANSLATE("Wi-Fi")
					: B_TRANSLATE("Ethernet (wired)");
				// The Linux name only where it tells two apart.
				if ((one.wireless ? wireless : wired) > 1)
					choice.label << ", " << one.name;
				list.push_back(choice);
			}
			return list;
		};
		adapter.get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return BString(state->adapter);
		};
		adapter.set = [state](const BString& value) -> status_t {
			std::lock_guard<std::mutex> guard(state->lock);
			state->adapter = value;
			state->waiting = false;
			state->dnsWaiting = false;
			return B_OK;
		};

		tab.Note("").get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			if (state->adapters.empty())
				return BString(B_TRANSLATE("This PC has no network adapter."));
			BString text(state->link ? B_TRANSLATE("Connected.")
				: B_TRANSLATE("Not connected."));
			if (state->mode == "auto" && !state->address.IsEmpty()) {
				text << " " << B_TRANSLATE("Address now:") << " "
					<< state->address;
			}
			return text;
		};

		Setting& mode = tab.Add(kPick, B_TRANSLATE("IP address"),
			kAdmin | kSlow);
		mode.choices = []() {
			return choices_of({"auto", B_TRANSLATE("Automatic (DHCP)"),
				"manual", B_TRANSLATE("Manual"),
				"off", B_TRANSLATE("Disabled")});
		};
		mode.get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return BString(state->mode);
		};
		mode.set = [state](const BString& value) -> status_t {
			BString adapter, address, mask, gateway;
			{
				std::lock_guard<std::mutex> guard(state->lock);
				adapter = state->adapter;
				address = state->address;
				mask = state->mask;
				gateway = state->gateway;
			}
			// A fixed address starts as the one in use, so nothing breaks
			// before the fields are filled in.
			if (value == "manual" && mask.IsEmpty())
				mask = "255.255.255.0";
			if (value == "manual" && address.IsEmpty()) {
				std::lock_guard<std::mutex> guard(state->lock);
				state->mode = value;
				state->mask = mask;
				state->waiting = true;
				return B_OK;
			}
			status_t status = store_addresses(adapter, value, address, mask,
				gateway);
			if (status == B_OK) {
				std::lock_guard<std::mutex> guard(state->lock);
				if (state->adapter == adapter) {
					state->waiting = false;
					state->mode = value;
					state->address = address;
					state->mask = mask;
				}
			}
			return status;
		};
		add_field(tab, B_TRANSLATE("Address"), state, &Addresses::address);
		add_field(tab, B_TRANSLATE("Netmask"), state, &Addresses::mask);
		add_field(tab, B_TRANSLATE("Gateway"), state, &Addresses::gateway);

		Setting& dns = tab.Add(kPick, B_TRANSLATE("DNS"), kAdmin | kSlow);
		dns.choices = []() {
			return choices_of({"auto", B_TRANSLATE("Automatic"),
				"manual", B_TRANSLATE("Manual")});
		};
		dns.get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return BString(state->manualDns ? "manual" : "auto");
		};
		dns.set = [state](const BString& value) -> status_t {
			bool manual = value == "manual";
			BString adapter, servers;
			{
				std::lock_guard<std::mutex> guard(state->lock);
				adapter = state->adapter;
				// They start as the ones in use, so nothing breaks before
				// the field is filled in.
				if (manual)
					servers = state->servers;
			}
			servers.ReplaceAll(",", "");
			status_t status = B_OK;
			if (!manual || !servers.IsEmpty())
				status = store_name_servers(adapter, servers, "");
			if (status == B_OK) {
				std::lock_guard<std::mutex> guard(state->lock);
				if (state->adapter == adapter) {
					state->manualDns = manual;
					state->dns = servers;
					state->domain = "";
					state->dnsWaiting = manual && servers.IsEmpty();
				}
			}
			return status;
		};
		dns.standard = "auto";
		add_dns_field(tab, B_TRANSLATE("DNS servers"), state, &Addresses::dns);
		add_dns_field(tab, B_TRANSLATE("Search domain"), state,
			&Addresses::domain);
		Setting& servers = tab.Note("");
		servers.get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			BString text(B_TRANSLATE("Name servers now:"));
			text << " " << (state->servers.IsEmpty() ? B_TRANSLATE("none")
				: state->servers.String());
			if (state->manualDns) {
				text << ". " << B_TRANSLATE("Up to three, with spaces "
					"between.");
			} else if (state->mode == "manual") {
				text << ". " << B_TRANSLATE("With a manual address, set the "
					"DNS servers too.");
			}
			return text;
		};
	}

	{
		Tab& tab = page.Add("restrictions", B_TRANSLATE("Restrictions"));
		Setting& lock = tab.Add(kCheck,
			B_TRANSLATE("Other accounts can only use networks I approve"),
			kAdmin | kSlow);
		std::shared_ptr<Policy> policy = std::make_shared<Policy>();
		tab.refresh = 3000000;
		tab.load = [policy]() -> std::function<void()> {
			Policy now = read_policy();
			return [policy, now]() { *policy = now; };
		};
		lock.get = [policy]() {
			return policy->known ? on_off(policy->locked) : BString();
		};
		lock.set = [](const BString& value) -> status_t {
			return set_policy("locked", value == "on");
		};
		lock.standard = "off";
		tab.Note(B_TRANSLATE("Approved networks are the Wi-Fi networks the "
			"administrator saved and shares, and the network ports of this "
			"PC."));
		tab.Note("").get = [policy]() {
			if (!policy->locked || policy->waiting == 0)
				return BString();
			return BString(policy->waiting == 1
				? B_TRANSLATE("One network adapter or phone that is plugged "
					"in now is not approved.")
				: B_TRANSLATE("Some network adapters or phones that are "
					"plugged in now are not approved."));
		};
		Setting& approve = tab.Add(kButton, "", kAdmin);
		approve.action = B_TRANSLATE("Approve what is plugged in now");
		approve.visible = [policy]() {
			return policy->locked && policy->waiting > 0;
		};
		approve.press = [](SettingsWindow* window) -> status_t {
			window->RunAside([window]() -> Worker::Done {
				status_t status = set_policy("approve", true);
				return [=]() {
					window->SetStatus(status == B_OK ? B_TRANSLATE("Approved.")
						: strerror(status));
				};
			});
			return B_OK;
		};
	}
	return page;
}
