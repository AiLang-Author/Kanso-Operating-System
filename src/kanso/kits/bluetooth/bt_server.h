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

#endif
