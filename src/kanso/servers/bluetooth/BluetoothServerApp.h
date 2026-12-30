#ifndef KANSO_BLUETOOTH_SERVER_APP_H
#define KANSO_BLUETOOTH_SERVER_APP_H

#include "BondStore.h"
#include "HidHost.h"
#include "MgmtLink.h"
#include "PanLink.h"
#include "SdpServer.h"

#include <Application.h>

class BluetoothServerApp : public BApplication {
public:
								BluetoothServerApp();

	virtual	void				ReadyToRun();
	virtual	void				Pulse();
	virtual	void				MessageReceived(BMessage* message);

private:
			void				Reply(BMessage* message, status_t status);
			void				Fill(BMessage* reply);

			void				Remember(BMessage* message);
			void				Settle();

			BondStore			fStore;
			MgmtLink			fLink;
			HidHost				fHid;
			SdpServer			fSdp;
			PanLink				fPan;
};

int bluetooth_server_main();

#endif
