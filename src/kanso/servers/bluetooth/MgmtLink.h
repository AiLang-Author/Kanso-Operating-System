#ifndef KANSO_MGMT_LINK_H
#define KANSO_MGMT_LINK_H

#include <SupportDefs.h>

#include <string>

#include "BondStore.h"

// Kernel Bluetooth management socket (AF_BLUETOOTH, HCI control channel).
// This is the interface bluetoothd would use. There is no BlueZ daemon.

class MgmtLink {
public:
	explicit					MgmtLink(BondStore* store);
								~MgmtLink();

			status_t			Refresh();
			// Reads what the kernel sent on its own. Brings a new adapter to
			// the saved state first.
			void				Tick();
			status_t			ApplyDefaults();
			// The device that finished pairing, once.
			std::string			TakePaired();
			void				SetNote(const char* text);
			status_t			SetPowered(bool on);
			status_t			SetDiscoverable(bool on);
			status_t			SetPairable(bool on);
			status_t			SetConnectable(bool on);
			status_t			SetLinkSecurity(bool on);
			status_t			SetSsp(bool on);
			status_t			SetLe(bool on);
			status_t			SetBredr(bool on);
			status_t			SetAdvertising(bool on);
			status_t			SetSecureConn(bool on);
			status_t			SetClass(uint8 major, uint8 minor);
			status_t			SetName(const char* name);
			status_t			StartInquiry();
			status_t			StopInquiry();
			status_t			Pair(const char* address, uint8 type);
			status_t			Unpair(const char* address, uint8 type);
			status_t			Disconnect(const char* address, uint8 type);
			status_t			CancelPair(const char* address, uint8 type);
			status_t			Confirm(bool accept);
			status_t			ReplyPin(const char* pin, bool accept);
			status_t			ReplyPasskey(uint32 passkey, bool accept);
			void				SetDetail(const char* text);

			const char*			Detail() const { return fDetail; }
			int					Version() const { return fVersion; }
			int					Revision() const { return fRevision; }
			int					AdapterCount() const { return fCount; }
			int					Index() const { return fIndex; }
			const char*			Address() const { return fAddress; }
			const char*			Name() const { return fName; }
			bool				Powered() const { return fPowered; }
			bool				Discoverable() const { return fDiscoverable; }
			bool				Pairable() const { return fPairable; }
			bool				Connectable() const { return fConnectable; }
			bool				LinkSecurity() const { return fLinkSecurity; }
			bool				Ssp() const { return fSsp; }
			bool				Bredr() const { return fBredr; }
			bool				Le() const { return fLe; }
			bool				Advertising() const { return fAdvertising; }
			bool				SecureConn() const { return fSecureConn; }
			bool				Discovering() const { return fDiscovering; }
			bool				Pairing() const { return fPairing; }
			uint32				Supported() const { return fSupported; }
			uint32				Current() const { return fCurrent; }
			int					HciVersion() const { return fHciVersion; }
			int					Manufacturer() const { return fManufacturer; }
			uint8				ClassByte(int index) const;
			int					Prompt() const { return fPrompt; }
			const char*			PromptAddress() const { return fPromptAddress; }
			int					PromptType() const { return fPromptType; }
			uint32				PromptValue() const { return fPromptValue; }
			int					PromptHint() const { return fPromptHint; }
			int					RemoteCount() const { return fRemoteCount; }
			const char*			RemoteLine(int index) const;
			const char*			RemoteAddress(int index) const;
			int					RemoteType(int index) const;
			bool				RemoteConnected(int index) const;
			bool				RemotePaired(int index) const;
			const char*			RemoteName(int index) const;
			uint32				RemoteClass(int index) const;

private:
			struct Remote {
				uint8			raw[6];
				char			address[18];
				char			name[128];
				uint8			type;
				int				rssi;
				bool			connected;
				bool			paired;
				uint32			deviceClass;
				char			maker[48];
				char			line[160];
			};

			bool				Ensure();
			bool				OpenSocket();
			bool				LoadModule(const char* name);
			void				Pump();
			bool				SendCommand(uint16 opcode, uint16 index,
									const void* param, uint16 paramLen);
			void				Answered(uint16 opcode, uint8 status);
			void				NoteKey(const uint8* body, uint16 len);
			bool				LoadKeys(uint16 index);
			void				MarkBonds();
			status_t			SetWhileOff(uint16 opcode, bool on);
			void				Close();
			void				ExplainErrno();
			bool				Transact(uint16 opcode, uint16 index,
									const void* param, uint16 paramLen,
									uint8* status, void* data, uint16 dataCap,
									uint16* dataLen,
									bool statusIsEnough = false,
									bool* complete = NULL);
			void				Absorb(uint16 opcode, const uint8* body,
									uint16 len);
			void				NoteDevice(const uint8* body, uint16 len);
			void				NoteLink(const uint8* body, uint16 len, bool up);
			void				NotePairDone(uint8 status);
			void				ApplyConnections(const uint8* data, uint16 len);
			std::string			Label(const Remote* remote) const;
			void				KeepName(const Remote* remote);
			void				RewriteLine(Remote* remote);
			Remote*				FindRemote(const char* address, uint8 type);
			Remote*				EnsureRemote(const uint8* raw, uint8 type);
			void				DropRemote(const char* address, uint8 type);
			void				ClearPrompt();
			void				ComposeDetail();
			bool				NeedAdapter(uint16* index);
			bool				EnsureRadio(uint16 index, bool connectable);
			status_t			SetMode(uint16 opcode, bool on);
			status_t			Fail(uint8 status);
			status_t			CommandAddress(uint16 opcode,
									const char* address, uint8 type,
									const uint8* extra, uint16 extraLen,
									bool statusIsEnough);
			static void			Put16(uint8* out, uint16 value);
			static void			Put32(uint8* out, uint32 value);
			static uint16		Get16(const uint8* in);
			static uint32		Get32(const uint8* in);

			BondStore*			fStore;
			int					fPrepared;
			char				fPairTarget[18];
			std::string			fPaired;
			int					fFd;
			char				fDetail[256];
			char				fPairNote[192];
			int					fVersion;
			int					fRevision;
			int					fCount;
			int					fIndex;
			char				fAddress[18];
			char				fName[249];
			bool				fPowered;
			bool				fDiscoverable;
			bool				fPairable;
			bool				fConnectable;
			bool				fLinkSecurity;
			bool				fSsp;
			bool				fBredr;
			bool				fLe;
			bool				fAdvertising;
			bool				fSecureConn;
			bool				fDiscovering;
			bool				fPairing;
			uint32				fSupported;
			uint32				fCurrent;
			int					fHciVersion;
			int					fManufacturer;
			uint8				fClass[3];
			int					fPrompt;
			int					fPromptType;
			int					fPromptHint;
			uint32				fPromptValue;
			uint8				fPromptRaw[6];
			char				fPromptAddress[18];
			Remote				fRemote[32];
			int					fRemoteCount;
};

#endif
