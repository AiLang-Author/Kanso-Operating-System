#ifndef KANSO_PHONE_SERVER_H
#define KANSO_PHONE_SERVER_H

#include <Application.h>
#include <Entry.h>
#include <Messenger.h>
#include <Node.h>
#include <String.h>

#include <bluetooth/FileSender.h>

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <thread>

// The Bluetooth preferences ask for the settings with PHSV_GET_SETTINGS and
// change them with PHSV_SET_SETTINGS. Both carry and return "folders".
#define PHSV_SIGNATURE_TYPE "application/x-vnd.Kanso-Phones"
#define PHSV_GET_SETTINGS 'phgs'
#define PHSV_SET_SETTINGS 'phss'


// Keeps a folder on the Desktop for each paired phone. A file put in it is
// sent to the phone, and what the phone sends appears in it. Also asks the
// person when a device wants to pair, whether or not the preferences are open.
class PhoneServer : public BApplication {
public:
								PhoneServer();
	virtual						~PhoneServer();

	virtual	void				ReadyToRun();
	virtual	void				Pulse();
	virtual	void				MessageReceived(BMessage* message);

private:
	// A file that was put in the folder and may still be growing.
	struct Arrival {
		off_t			size = -1;
		time_t			modified = 0;
	};

	struct Phone {
		BString			address;
		BString			name;
		BString			path;
		node_ref		folder;
		bool			watched = false;
		std::map<std::string, Arrival> arrivals;
		// Files this server put there itself, and when.
		std::map<std::string, bigtime_t> received;
		std::unique_ptr<FileSender> sender;
	};

	// What is known of a paired device that has no folder.
	struct Candidate {
		bool			asking = false;
		bool			refused = false;
		bigtime_t		nextTry = 0;
	};

			void				_LoadSettings();
			void				_SaveSettings();
			void				_LookForPairing();
			void				_AnswerPairing(BMessage* message);
			void				_LookForPhones();
			void				_AskDevice(const BString& address);
			Phone*				_AddPhone(const BString& address,
									const BString& name);
			Phone*				_FindPhone(const char* address);
			status_t			_OpenFolder(Phone& phone, bool create);
			void				_CloseFolder(Phone& phone);
			void				_FolderChanged(BMessage* message);
			void				_CheckArrivals(Phone& phone);
			void				_FileReceived(BMessage* message);
			void				_SendProgress(BMessage* message);
			void				_SendDone(BMessage* message);
			void				_Notify(const Phone& phone, const char* title,
									const BString& text, bool error = false,
									float progress = -1);
			void				_Listen();

			bool				fFolders;
			std::map<std::string, Phone> fPhones;
			std::map<std::string, Candidate> fCandidates;
			BMessage			fSettings;
			// The pairing question on the screen.
			BMessenger			fQuestion;
			BString				fQuestionAbout;
			std::thread			fListener;
			std::atomic<bool>	fQuit;
			int32				fTicks;
};

#endif
