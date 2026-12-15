#include "BluetoothServerApp.h"

#include <bt_server.h>

#include <stdio.h>
#include <string.h>


BluetoothServerApp::BluetoothServerApp()
	:
	BApplication(BTSV_SIGNATURE_TYPE)
{
}


void
BluetoothServerApp::Fill(BMessage* reply)
{
	reply->AddInt32("version", fLink.Version());
	reply->AddInt32("revision", fLink.Revision());
	reply->AddInt32("count", fLink.AdapterCount());
	reply->AddInt32("index", fLink.Index());
	reply->AddString("address", fLink.Address());
	reply->AddString("name", fLink.Name());
	reply->AddBool("powered", fLink.Powered());
	reply->AddBool("discoverable", fLink.Discoverable());
	reply->AddBool("pairable", fLink.Pairable());
	reply->AddBool("discovering", fLink.Discovering());
	reply->AddString("detail", fLink.Detail());
	for (int i = 0; i < fLink.RemoteCount(); i++)
		reply->AddString("device", fLink.RemoteLine(i));
}


void
BluetoothServerApp::Reply(BMessage* message, status_t status)
{
	char why[256];
	why[0] = '\0';
	if (status != B_OK)
		snprintf(why, sizeof(why), "%s", fLink.Detail());
	status_t refreshed = fLink.Refresh();
	if (why[0] != '\0')
		fLink.SetDetail(why);
	else
		status = refreshed;

	BMessage reply(status == B_OK ? 'okok' : 'fail');
	reply.AddInt32("error", status);
	Fill(&reply);
	message->SendReply(&reply);
}


void
BluetoothServerApp::MessageReceived(BMessage* message)
{
	status_t status = B_OK;
	switch (message->what) {
		case BTSV_GET_STATE:
			break;
		case BTSV_SET_POWERED:
			status = fLink.SetPowered(message->FindBool("powered"));
			break;
		case BTSV_SET_DISCOVERABLE:
			status = fLink.SetDiscoverable(message->FindBool("discoverable"));
			break;
		case BTSV_SET_PAIRABLE:
			status = fLink.SetPairable(message->FindBool("pairable"));
			break;
		case BTSV_START_INQUIRY:
			status = fLink.StartInquiry();
			break;
		case BTSV_STOP_INQUIRY:
			status = fLink.StopInquiry();
			break;
		case BTSV_SET_NAME:
		{
			const char* name = NULL;
			if (message->FindString("name", &name) != B_OK)
				name = "";
			status = fLink.SetName(name);
			break;
		}
		default:
			fLink.SetDetail("Unknown Bluetooth request.");
			status = B_BAD_VALUE;
			break;
	}
	Reply(message, status);
}


int
bluetooth_server_main()
{
	BluetoothServerApp app;
	app.Run();
	return 0;
}
