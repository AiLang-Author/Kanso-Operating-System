/*
 * Copyright 2015 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ADDRESS_ADD_ON_H
#define ADDRESS_ADD_ON_H


#include <NetworkSettings.h>
#include <NetworkSettingsAddOn.h>


BNetworkKit::BNetworkSettingsAddOn*
	CreateAddressAddOn(BNetworkKit::BNetworkSettings& settings);


#endif	// ADDRESS_ADD_ON_H
