#ifndef KANSO_BT_KIT_SUPPORT_H
#define KANSO_BT_KIT_SUPPORT_H

#include <Message.h>

namespace Bluetooth {

// Sends the request to bluetooth_server. The reply carries the state of the
// adapter and every device, whether or not the request worked.
status_t AskServer(BMessage& request, BMessage& reply);

}

#endif
