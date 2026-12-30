#ifndef KANSO_BLUETOOTH_AUDIO_H
#define KANSO_BLUETOOTH_AUDIO_H

#include <stdint.h>

// bluetooth_server sends one of these over the system service socket for each
// channel to or from a speaker, with the connected channel attached.
#define BT_AUDIO_SERVICE	"bluetooth-audio"

struct BluetoothAudioChannel {
	char		address[18];
	char		name[128];
	// This PC opened the channel, not the device.
	uint8_t		dialled;
};

// In the session's runtime directory, one line for each output that is ready:
// address, node name and shown name, with tabs between.
#define BT_AUDIO_LIST		"kanso-bluetooth-outputs"

#endif
