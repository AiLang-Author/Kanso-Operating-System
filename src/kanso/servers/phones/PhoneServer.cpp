#include "PhoneServer.h"

#include <Alert.h>
#include <Bitmap.h>
#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <IconUtils.h>
#include <Invoker.h>
#include <NodeInfo.h>
#include <NodeMonitor.h>
#include <Notification.h>
#include <Path.h>
#include <Resources.h>
#include <Roster.h>

#include <bluetooth/RemoteDevice.h>

#include <poll.h>
#include <stdio.h>
#include <unistd.h>

#include <vector>

#include <bt_server.h>

#include "BluetoothSocket.h"
#include "KitSupport.h"
#include "ObexReceiver.h"


namespace {

const uint32 kDeviceAnswered = 'phda';
const uint32 kFileReceived = 'phfr';
const uint32 kReceiving = 'phrp';
const uint32 kPairingAnswered = 'phpa';
const char* const kPreferences = "application/x-vnd.Kanso-Bluetooth";
const bigtime_t kAskAgainAfter = 60000000;
const bigtime_t kForgetReceivedAfter = 10000000;
const int32 kTicksBetweenLooks = 3;


const void*
IconData(size_t* size)
{
	return be_app->AppResources()->LoadResource(B_VECTOR_ICON_TYPE,
		"BEOS:ICON", size);
}


// A name that is free in the folder: "photo.jpg", "photo 2.jpg", ...
BString
FreeName(const BDirectory& folder, const BString& wanted)
{
	BString name(wanted);
	int32 dot = wanted.FindLast('.');
	if (dot <= 0)
		dot = wanted.Length();
	for (int32 i = 2; folder.Contains(name); i++) {
		name.SetTo(wanted, dot);
		name << " " << i << (wanted.String() + dot);
	}
	return name;
}


status_t
WaitingRoom(BPath* path)
{
	status_t status = find_directory(B_USER_CACHE_DIRECTORY, path, true);
	if (status == B_OK)
		status = path->Append("phone_server");
	if (status == B_OK)
		status = create_directory(path->Path(), 0700);
	return status;
}


// Keeps a file aside until it is whole, then hands it to the server.
class Inbox : public Bluetooth::ObexSink {
public:
	explicit Inbox(const BString& address)
		:
		fAddress(address),
		fSize(0),
		fGot(0),
		fReported(0)
	{
	}

	bool Begin(const std::string& name, uint32 size) override
	{
		BPath path;
		if (WaitingRoom(&path) != B_OK)
			return false;
		static std::atomic<int> sNumber(0);
		BString file;
		file << (int32)getpid() << "-" << (int32)++sNumber;
		path.Append(file);
		fPath = path.Path();
		fName = name.c_str();
		fSize = size;
		fGot = 0;
		fReported = 0;
		return fFile.SetTo(fPath, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE)
			== B_OK;
	}

	bool Write(const uint8* data, size_t size) override
	{
		if (fFile.WriteExactly(data, size) != B_OK)
			return false;
		fGot += size;
		if (system_time() - fReported > 1000000) {
			fReported = system_time();
			BMessage message = Message(kReceiving);
			message.AddFloat("progress",
				fSize > 0 ? (float)((double)fGot / fSize) : 0);
			be_app->PostMessage(&message);
		}
		return true;
	}

	bool End(bool whole) override
	{
		bool kept = whole && fFile.Sync() == B_OK;
		fFile.Unset();
		if (!kept) {
			unlink(fPath);
			return false;
		}
		BMessage message = Message(kFileReceived);
		message.AddString("path", fPath);
		return be_app->PostMessage(&message) == B_OK;
	}

private:
	BMessage Message(uint32 what)
	{
		BMessage message(what);
		message.AddString("address", fAddress);
		message.AddString("name", fName);
		return message;
	}

	BString		fAddress;
	BString		fName;
	BString		fPath;
	BFile		fFile;
	uint64		fSize;
	uint64		fGot;
	bigtime_t	fReported;
};

}


PhoneServer::PhoneServer()
	:
	BApplication(PHSV_SIGNATURE_TYPE),
	fFolders(true),
	fQuit(false),
	fTicks(0)
{
}


PhoneServer::~PhoneServer()
{
	fQuit = true;
	if (fListener.joinable())
		fListener.join();
	stop_watching(this);
}


void
PhoneServer::ReadyToRun()
{
	_LoadSettings();
	// A transfer that a restart cut off.
	BPath path;
	if (WaitingRoom(&path) == B_OK) {
		BDirectory room(path.Path());
		BEntry entry;
		while (room.GetNextEntry(&entry) == B_OK)
			entry.Remove();
	}
	fListener = std::thread(&PhoneServer::_Listen, this);
	SetPulseRate(1000000);
	_LookForPhones();
}


void
PhoneServer::Pulse()
{
	_LookForPairing();
	for (auto& entry : fPhones)
		_CheckArrivals(entry.second);
	if (++fTicks % kTicksBetweenLooks == 0)
		_LookForPhones();
}


void
PhoneServer::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_NODE_MONITOR:
			_FolderChanged(message);
			break;
		case B_BLUETOOTH_SEND_PROGRESS:
			_SendProgress(message);
			break;
		case B_BLUETOOTH_SEND_DONE:
			_SendDone(message);
			break;
		case kPairingAnswered:
			_AnswerPairing(message);
			break;
		case kFileReceived:
			_FileReceived(message);
			break;
		case kReceiving:
		{
			Phone* phone = _FindPhone(message->GetString("address", ""));
			if (phone != NULL) {
				_Notify(*phone, "Receiving a file",
					message->GetString("name", ""), false,
					message->GetFloat("progress", 0));
			}
			break;
		}
		case kDeviceAnswered:
		{
			BString address = message->GetString("address", "");
			auto found = fCandidates.find(address.String());
			if (found == fCandidates.end())
				break;
			found->second.asking = false;
			if (message->GetInt32("status", B_ERROR) != B_OK)
				found->second.nextTry = system_time() + kAskAgainAfter;
			else if (!message->GetBool("files", false))
				found->second.refused = true;
			else
				_AddPhone(address, message->GetString("name", "Phone"));
			break;
		}
		case PHSV_SET_SETTINGS:
		{
			bool folders = message->GetBool("folders", fFolders);
			if (folders != fFolders) {
				fFolders = folders;
				for (auto& entry : fPhones) {
					if (fFolders)
						_OpenFolder(entry.second, true);
					else
						_CloseFolder(entry.second);
				}
				_SaveSettings();
			}
		}
		// fall through
		case PHSV_GET_SETTINGS:
		{
			BMessage reply(B_REPLY);
			reply.AddBool("folders", fFolders);
			message->SendReply(&reply);
			break;
		}
		default:
			BApplication::MessageReceived(message);
			break;
	}
}


void
PhoneServer::_LoadSettings()
{
	BPath path;
	BFile file;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK
		&& path.Append("phone_server_settings") == B_OK
		&& file.SetTo(path.Path(), B_READ_ONLY) == B_OK)
		fSettings.Unflatten(&file);
	fFolders = fSettings.GetBool("folders", true);
}


void
PhoneServer::_SaveSettings()
{
	fSettings.RemoveName("folders");
	fSettings.AddBool("folders", fFolders);
	BPath path;
	BFile file;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path, true) != B_OK
		|| path.Append("phone_server_settings") != B_OK
		|| file.SetTo(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE)
			!= B_OK
		|| fSettings.Flatten(&file) != B_OK)
		fprintf(stderr, "phone_server: could not save the settings\n");
}


// The preferences ask the question themselves while they are open.
void
PhoneServer::_LookForPairing()
{
	BMessage request(BTSV_GET_STATE);
	BMessage state;
	if (Bluetooth::AskServer(request, state) != B_OK)
		return;
	int32 kind = state.GetInt32("prompt", BT_PROMPT_NONE);
	BString address = state.GetString("prompt_address", "");
	int32 number = state.GetInt32("prompt_value", 0);
	BString about;
	if (kind != BT_PROMPT_NONE)
		about << address << " " << number;
	if (about == fQuestionAbout)
		return;

	// Answered elsewhere, given up by the device, or a new one.
	if (fQuestion.IsValid())
		fQuestion.SendMessage(B_QUIT_REQUESTED);
	fQuestion = BMessenger();
	fQuestionAbout = "";
	if (kind == BT_PROMPT_NONE || be_roster->IsRunning(kPreferences))
		return;
	fQuestionAbout = about;
	if (kind != BT_PROMPT_CONFIRM) {
		// A number has to be typed. The preferences have the window for it.
		be_roster->Launch(kPreferences);
		return;
	}

	BString name = RemoteDevice(address).GetFriendlyName();
	BString text;
	if (state.GetInt32("prompt_hint", 0) != 0)
		text.SetToFormat("%s wants to pair with this computer.", name.String());
	else {
		text.SetToFormat("%s wants to pair with this computer.\n\n"
			"Is it showing the number %06" B_PRIu32 "?", name.String(),
			(uint32)number);
	}
	BAlert* alert = new BAlert("Pair", text, "Cancel", "Pair", NULL,
		B_WIDTH_AS_USUAL, B_INFO_ALERT);
	alert->SetWorkspaces(B_ALL_WORKSPACES);
	alert->SetFeel(B_FLOATING_ALL_WINDOW_FEEL);
	BMessage* answer = new BMessage(kPairingAnswered);
	answer->AddString("about", about);
	fQuestion = BMessenger(alert);
	alert->Go(new BInvoker(answer, this));
}


void
PhoneServer::_AnswerPairing(BMessage* message)
{
	// Not for a question that has since been replaced.
	if (fQuestionAbout != message->GetString("about", ""))
		return;
	BMessage request(BTSV_CONFIRM);
	request.AddBool("accept", message->GetInt32("which", 0) == 1);
	BMessage reply;
	Bluetooth::AskServer(request, reply);
}


// fSettings holds the folder of each phone under its address, so the phone
// needs to be asked what it can do only once.
void
PhoneServer::_LookForPhones()
{
	RemoteDevicesList devices;
	if (RemoteDevice::GetRemoteDevices(devices) != B_OK)
		return;
	std::map<std::string, bool> paired;
	for (int32 i = 0; i < devices.CountItems(); i++) {
		RemoteDevice* device = devices.ItemAt(i);
		if (!device->IsTrustedDevice() || device->IsInputDevice())
			continue;
		BString address = bdaddrUtils::ToString(device->GetBluetoothAddress());
		paired[address.String()] = true;
		if (Phone* phone = _FindPhone(address)) {
			phone->name = device->GetFriendlyName();
			continue;
		}
		if (fSettings.HasString(address)) {
			_AddPhone(address, device->GetFriendlyName());
			continue;
		}
		Candidate& candidate = fCandidates[address.String()];
		if (!candidate.asking && !candidate.refused
			&& system_time() >= candidate.nextTry) {
			candidate.asking = true;
			_AskDevice(address);
		}
	}

	for (auto entry = fPhones.begin(); entry != fPhones.end();) {
		if (paired.count(entry->first) == 0) {
			// Forgotten in the preferences. Its files stay.
			_CloseFolder(entry->second);
			fSettings.RemoveName(entry->first.c_str());
			_SaveSettings();
			entry = fPhones.erase(entry);
		} else
			entry++;
	}
	for (auto entry = fCandidates.begin(); entry != fCandidates.end();) {
		if (paired.count(entry->first) == 0 && !entry->second.asking)
			entry = fCandidates.erase(entry);
		else
			entry++;
	}
}


void
PhoneServer::_AskDevice(const BString& address)
{
	std::thread([address] {
		RemoteDevice device(address);
		bool files = false;
		status_t status = device.HasService(B_BT_SERVICE_OBJECT_PUSH, &files);
		BMessage message(kDeviceAnswered);
		message.AddString("address", address);
		message.AddString("name", device.GetFriendlyName());
		message.AddInt32("status", status);
		message.AddBool("files", files);
		be_app->PostMessage(&message);
	}).detach();
}


PhoneServer::Phone*
PhoneServer::_FindPhone(const char* address)
{
	auto found = fPhones.find(address);
	return found != fPhones.end() ? &found->second : NULL;
}


PhoneServer::Phone*
PhoneServer::_AddPhone(const BString& address, const BString& name)
{
	fCandidates.erase(address.String());
	Phone& phone = fPhones[address.String()];
	phone.address = address;
	phone.name = name;
	bool known = fSettings.HasString(address);
	phone.path = fSettings.GetString(address, "");
	if (!known) {
		fSettings.AddString(address, "");
		_SaveSettings();
	}
	if (fFolders) {
		status_t status = _OpenFolder(phone, true);
		if (status != B_OK) {
			fprintf(stderr, "phone_server: no folder for %s: %s\n",
				name.String(), strerror(status));
		}
	}
	return &phone;
}


status_t
PhoneServer::_OpenFolder(Phone& phone, bool create)
{
	BDirectory folder;
	if (phone.watched && folder.SetTo(&phone.folder) == B_OK)
		return B_OK;
	if (phone.path.IsEmpty() || folder.SetTo(phone.path) != B_OK) {
		if (!create)
			return B_ENTRY_NOT_FOUND;
		BPath desktop;
		status_t status = find_directory(B_DESKTOP_DIRECTORY, &desktop, true);
		if (status != B_OK)
			return status;
		BDirectory parent(desktop.Path());
		BString name = FreeName(parent, Bluetooth::SafeFileName(
			std::string(phone.name.String())).c_str());
		status = parent.CreateDirectory(name, &folder);
		if (status != B_OK)
			return status;
		desktop.Append(name);
		phone.path = desktop.Path();
		fSettings.RemoveName(phone.address);
		fSettings.AddString(phone.address, phone.path);
		_SaveSettings();
	}
	size_t size;
	const void* icon = IconData(&size);
	if (icon != NULL)
		BNodeInfo(&folder).SetIcon((const uint8*)icon, size);
	status_t status = folder.GetNodeRef(&phone.folder);
	if (status == B_OK)
		status = watch_node(&phone.folder, B_WATCH_DIRECTORY, this);
	phone.watched = status == B_OK;
	return status;
}


// The folder goes when it is empty. Files in it are the person's own.
void
PhoneServer::_CloseFolder(Phone& phone)
{
	if (phone.watched)
		watch_node(&phone.folder, B_STOP_WATCHING, this);
	phone.watched = false;
	phone.arrivals.clear();
	BDirectory folder(phone.path);
	if (phone.path.IsEmpty() || folder.InitCheck() != B_OK)
		return;
	if (folder.CountEntries() == 0) {
		BEntry entry(phone.path);
		folder.Unset();
		entry.Remove();
	} else
		folder.RemoveAttr("BEOS:ICON");
}


void
PhoneServer::_FolderChanged(BMessage* message)
{
	int32 opcode = message->GetInt32("opcode", 0);
	const char* field = opcode == B_ENTRY_CREATED ? "directory"
		: opcode == B_ENTRY_MOVED ? "to directory" : NULL;
	if (field == NULL)
		return;
	int64 directory = message->GetInt64(field, -1);
	const char* name = message->GetString("name", "");
	// A new name for a file that was already there.
	if (opcode == B_ENTRY_MOVED
		&& message->GetInt64("from directory", -1) == directory)
		return;
	for (auto& entry : fPhones) {
		Phone& phone = entry.second;
		if (!phone.watched || (int64)phone.folder.node != directory)
			continue;
		if (phone.received.erase(name) == 0 && name[0] != '.')
			phone.arrivals[name] = Arrival();
	}
}


// Sends what was put in the folder, once nothing writes to it any more.
void
PhoneServer::_CheckArrivals(Phone& phone)
{
	for (auto entry = phone.received.begin(); entry != phone.received.end();) {
		if (system_time() - entry->second > kForgetReceivedAfter)
			entry = phone.received.erase(entry);
		else
			entry++;
	}
	if (phone.arrivals.empty() || !phone.watched)
		return;

	BDirectory folder(&phone.folder);
	bool settled = true;
	std::vector<entry_ref> files;
	for (auto entry = phone.arrivals.begin(); entry != phone.arrivals.end();) {
		BEntry file(&folder, entry->first.c_str());
		struct stat info;
		entry_ref ref;
		if (file.GetStat(&info) != B_OK || file.GetRef(&ref) != B_OK) {
			entry = phone.arrivals.erase(entry);
			continue;
		}
		if (S_ISDIR(info.st_mode)) {
			_Notify(phone, "Not sent", BString("\"") << entry->first.c_str()
				<< "\" is a folder. Bluetooth sends files only.", true);
			entry = phone.arrivals.erase(entry);
			continue;
		}
		Arrival& seen = entry->second;
		if (seen.size != info.st_size || seen.modified != info.st_mtime) {
			seen.size = info.st_size;
			seen.modified = info.st_mtime;
			settled = false;
		}
		files.push_back(ref);
		entry++;
	}
	if (!settled || files.empty() || phone.sender != nullptr)
		return;

	phone.sender.reset(new FileSender(phone.address, BMessenger(this)));
	for (const entry_ref& ref : files)
		phone.sender->AddFile(ref);
	phone.arrivals.clear();
	if (phone.sender->Start() != B_OK)
		phone.sender.reset();
}


void
PhoneServer::_SendProgress(BMessage* message)
{
	Phone* phone = _FindPhone(message->GetString("address", ""));
	if (phone == NULL)
		return;
	int64 size = message->GetInt64("size", 0);
	int64 sent = message->GetInt64("sent", 0);
	BString text(message->GetString("name", ""));
	if (sent == 0)
		text << ": accept it on the phone.";
	_Notify(*phone, "Sending a file", text, false,
		size > 0 ? (float)((double)sent / size) : 0);
}


void
PhoneServer::_SendDone(BMessage* message)
{
	Phone* phone = _FindPhone(message->GetString("address", ""));
	if (phone == NULL)
		return;
	phone->sender.reset();
	int32 sent = message->GetInt32("sent", 0);
	if (message->GetInt32("error", B_ERROR) == B_OK) {
		BString text;
		text << sent << (sent == 1 ? " file" : " files") << " sent.";
		_Notify(*phone, "Sent", text);
	} else
		_Notify(*phone, "Not sent", message->GetString("text", ""), true);
}


void
PhoneServer::_FileReceived(BMessage* message)
{
	BString address = message->GetString("address", "");
	BString name = message->GetString("name", "Received file");
	BEntry entry(message->GetString("path", ""));
	Phone* phone = _FindPhone(address);
	if (phone == NULL)
		phone = _AddPhone(address, RemoteDevice(address).GetFriendlyName());

	BDirectory folder;
	bool own = fFolders && _OpenFolder(*phone, true) == B_OK;
	if (own)
		folder.SetTo(&phone->folder);
	else {
		BPath home;
		find_directory(B_USER_DIRECTORY, &home);
		home.Append("Downloads");
		create_directory(home.Path(), 0755);
		folder.SetTo(home.Path());
	}
	name = FreeName(folder, name);
	if (own)
		phone->received[name.String()] = system_time();
	status_t status = entry.MoveTo(&folder, name);
	if (status != B_OK) {
		_Notify(*phone, "Not received", BString("Could not save \"") << name
			<< "\": " << strerror(status) << ".", true);
		entry.Remove();
		return;
	}
	entry_ref ref;
	if (entry.GetRef(&ref) == B_OK)
		update_mime_info(BPath(&ref).Path(), false, false, false);
	_Notify(*phone, "Received", own ? name
		: BString(name) << " is in Downloads.");
}


void
PhoneServer::_Notify(const Phone& phone, const char* title,
	const BString& text, bool error, float progress)
{
	BNotification note(error ? B_ERROR_NOTIFICATION
		: progress >= 0 ? B_PROGRESS_NOTIFICATION : B_INFORMATION_NOTIFICATION);
	note.SetGroup(phone.name);
	note.SetTitle(title);
	note.SetContent(text);
	// One bubble for each phone, from the first progress to the result.
	note.SetMessageID(phone.address);
	if (progress >= 0)
		note.SetProgress(progress);
	size_t size;
	const void* icon = IconData(&size);
	BBitmap bitmap(BRect(0, 0, 31, 31), B_RGBA32);
	if (icon != NULL && BIconUtils::GetVectorIcon((const uint8*)icon, size,
			&bitmap) == B_OK)
		note.SetIcon(&bitmap);
	entry_ref folder;
	if (phone.watched && get_ref_for_path(phone.path, &folder) == B_OK)
		note.SetOnClickFile(&folder);
	note.Send();
}


void
PhoneServer::_Listen()
{
	while (!fQuit) {
		int listener = Bluetooth::ListenRfcomm(BT_FILES_CHANNEL);
		if (listener < 0) {
			// No adapter yet, or another person's session has it.
			for (int i = 0; i < 5 && !fQuit; i++)
				sleep(1);
			continue;
		}
		while (!fQuit) {
			struct pollfd waiting = { listener, POLLIN, 0 };
			int ready = poll(&waiting, 1, 1000);
			if (ready <= 0)
				continue;
			bdaddr_t address;
			int socket = Bluetooth::AcceptRfcomm(listener, &address);
			if (socket < 0)
				break;
			RemoteDevice device(address);
			if (!device.IsTrustedDevice()) {
				close(socket);
				continue;
			}
			Inbox inbox(bdaddrUtils::ToString(address));
			Bluetooth::ObexReceiver receiver(socket, &inbox,
				[this] { return fQuit.load(); });
			receiver.Run();
		}
		close(listener);
	}
}
