#ifndef KANSO_BLUETOOTH_SERVER_APP_H
#define KANSO_BLUETOOTH_SERVER_APP_H

#include "MgmtLink.h"

#include <Application.h>

class BluetoothServerApp : public BApplication {
public:
								BluetoothServerApp();

	virtual	void				MessageReceived(BMessage* message);

private:
			void				Reply(BMessage* message, status_t status);
			void				Fill(BMessage* reply);

			MgmtLink			fLink;
};

int bluetooth_server_main();

#endif
