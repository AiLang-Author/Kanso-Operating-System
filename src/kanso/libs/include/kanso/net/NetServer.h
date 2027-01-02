/*
 * Copyright 2006-2015, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef _NET_SERVER_H
#define _NET_SERVER_H


#define kNetServerSignature		"application/x-vnd.kanso-net_server"

#define kMsgConfigureInterface		'COif'
#define kMsgAutoConfigureFailed		'COaf'
#define kMsgConfigureResolver		'COrs'
#define kMsgCountPersistentNetworks	'CPnw'
#define kMsgGetPersistentNetwork	'GPnw'
#define kMsgAddPersistentNetwork	'APnw'
#define kMsgRemovePersistentNetwork	'RPnw'
#define kMsgJoinNetwork				'JNnw'
#define kMsgLeaveNetwork			'LVnw'
#define kMsgAutoJoinNetwork			'AJnw'
#define kMsgIsServiceRunning		'IRsv'
#define kMsgSetInterfaceSettings	'SIif'
/* device, nameserver (up to 3, none: automatic), domain (may be missing).
   For the administrator. kMsgSetInterfaceSettings leaves these alone. */
#define kMsgSetNameServers			'SNif'
/* The clock from the network. Get answers known, sync, server[], running and
   error. Set (sync, server[], both may be missing) and Ask (now) are for the
   administrator. Ask only starts it: Get says when it is done. */
#define kMsgGetNetworkTime			'GNtm'
#define kMsgSetNetworkTime			'SNtm'
#define kMsgAskNetworkTime			'ANtm'
/* "device" and "command", one of SCAN, SCAN_RESULTS and STATUS. Answers with
   "reply". The Wi-Fi program itself talks to root only. */
#define kMsgQueryWireless			'QWnw'
/* Who may use which network. The reply has the bools "known", "admin",
   "locked", "share_new" and "may_join", and one "waiting" per adapter that
   the administrator has not approved. */
#define kMsgGetNetworkPolicy		'GPpy'
/* The administrator's: "network" with "shared", "share_new", "locked", or
   "approve" for every adapter that is plugged in now. */
#define kMsgSetNetworkPolicy		'SPpy'


#endif	// _NET_SERVER_H
