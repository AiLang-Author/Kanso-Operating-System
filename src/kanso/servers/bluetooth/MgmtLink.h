#ifndef KANSO_MGMT_LINK_H
#define KANSO_MGMT_LINK_H

#include <SupportDefs.h>

// Kernel Bluetooth management socket (AF_BLUETOOTH, HCI control channel).
// This is the interface bluetoothd would use. There is no BlueZ daemon.

class MgmtLink {
public:
								MgmtLink();
								~MgmtLink();

			status_t			Refresh();
			status_t			SetPowered(bool on);
			status_t			SetDiscoverable(bool on);
			status_t			SetPairable(bool on);
			status_t			SetName(const char* name);
			status_t			StartInquiry();
			status_t			StopInquiry();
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
			bool				Discovering() const { return fDiscovering; }
			int					RemoteCount() const { return fRemoteCount; }
			const char*			RemoteLine(int index) const;

private:
			struct Remote {
				char			address[18];
				uint8			type;
				char			line[160];
			};

			bool				Ensure();
			bool				OpenSocket();
			bool				LoadModule();
			void				Close();
			void				ExplainErrno();
			bool				Transact(uint16 opcode, uint16 index,
									const void* param, uint16 paramLen,
									uint8* status, void* data, uint16 dataCap,
									uint16* dataLen);
			void				Absorb(uint16 opcode, const uint8* body,
									uint16 len);
			void				NoteDevice(const uint8* body, uint16 len);
			bool				NeedAdapter(uint16* index);
			status_t			SetMode(uint16 opcode, bool on);
			static void			Put16(uint8* out, uint16 value);
			static uint16		Get16(const uint8* in);
			static uint32		Get32(const uint8* in);

			int					fFd;
			char				fDetail[256];
			int					fVersion;
			int					fRevision;
			int					fCount;
			int					fIndex;
			char				fAddress[18];
			char				fName[249];
			bool				fPowered;
			bool				fDiscoverable;
			bool				fPairable;
			bool				fDiscovering;
			Remote				fRemote[32];
			int					fRemoteCount;
};

#endif
