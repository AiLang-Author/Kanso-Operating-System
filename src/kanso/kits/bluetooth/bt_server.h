#ifndef KANSO_BT_SERVER_H
#define KANSO_BT_SERVER_H

// bluetooth_server owns the kernel management socket. The preflet sends
// these messages. A reply what of 'okok' means the kernel answered.
// 'fail' carries "error" and "detail". Adapter fields are present either way.

#define BTSV_SIGNATURE_TYPE "application/x-vnd.Kanso-BTSRV"
#define BTUI_SIGNATURE_TYPE "application/x-vnd.Kanso-Bluetooth"

#define BTSV_GET_STATE 'bgst'
#define BTSV_SET_POWERED 'bpwr'
#define BTSV_SET_DISCOVERABLE 'bdis'
#define BTSV_SET_PAIRABLE 'bpar'
#define BTSV_START_INQUIRY 'bscn'
#define BTSV_STOP_INQUIRY 'bstp'
#define BTSV_SET_NAME 'bnam'
#define BTSV_SET_CONNECTABLE 'bcnt'
#define BTSV_SET_LINK_SECURITY 'blnk'
#define BTSV_SET_SSP 'bssp'
#define BTSV_SET_LE 'bsle'
#define BTSV_SET_BREDR 'bbrd'
#define BTSV_SET_ADVERTISING 'badv'
#define BTSV_SET_SECURE_CONN 'bsec'
#define BTSV_SET_CLASS 'bcls'
#define BTSV_PAIR 'bprd'
#define BTSV_UNPAIR 'bupr'
#define BTSV_DISCONNECT 'bdsc'
#define BTSV_CANCEL_PAIR 'bcpr'
#define BTSV_CONFIRM 'bcfy'
#define BTSV_PIN_REPLY 'bpin'
#define BTSV_PASSKEY_REPLY 'bpky'
#define BTSV_CONNECT 'bcon'
#define BTSV_RESET_DEFAULTS 'bdef'
// "address", and "on" to use that phone's internet or to stop.
#define BTSV_SET_NETWORK 'bnet'

// Kernel management setting bits. A checkbox is live only when "supported"
// contains the bit. "current" is the adapter's present state.
#define BT_SETTING_POWERED			0x00000001u
#define BT_SETTING_CONNECTABLE		0x00000002u
#define BT_SETTING_FAST_CONNECTABLE	0x00000004u
#define BT_SETTING_DISCOVERABLE		0x00000008u
#define BT_SETTING_BONDABLE			0x00000010u
#define BT_SETTING_LINK_SECURITY	0x00000020u
#define BT_SETTING_SSP				0x00000040u
#define BT_SETTING_BREDR			0x00000080u
#define BT_SETTING_HS				0x00000100u
#define BT_SETTING_LE				0x00000200u
#define BT_SETTING_ADVERTISING		0x00000400u
#define BT_SETTING_SECURE_CONN		0x00000800u

// The RFCOMM channel phone_server takes files on. bluetooth_server tells
// other devices about it.
#define BT_FILES_CHANNEL			12

#define BT_PROMPT_NONE				0
#define BT_PROMPT_CONFIRM			1
#define BT_PROMPT_PIN				2
#define BT_PROMPT_PASSKEY			3

#endif
