/*
 * Copyright 2015-2017 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */

// Kanso has no launch_daemon: kanso-svc starts the services and the
// registrar publishes its port by name. Every request answers
// B_NOT_SUPPORTED, and a port lookup answers B_NAME_NOT_FOUND, which is
// what the daemon client returned when it found no daemon.


#include <LaunchRoster.h>

#include <StringList.h>


BLaunchRoster::BLaunchRoster()
{
}


BLaunchRoster::~BLaunchRoster()
{
}


status_t
BLaunchRoster::InitCheck() const
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetData(BMessage& data)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetData(const char* signature, BMessage& data)
{
	return B_NOT_SUPPORTED;
}


port_id
BLaunchRoster::GetPort(const char* name)
{
	return B_NAME_NOT_FOUND;
}


port_id
BLaunchRoster::GetPort(const char* signature, const char* name)
{
	return B_NAME_NOT_FOUND;
}


status_t
BLaunchRoster::Target(const char* name, const BMessage& data,
	const char* baseName)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::Target(const char* name, const BMessage* data,
	const char* baseName)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::StopTarget(const char* name, bool force)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::Start(const char* name)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::Stop(const char* name, bool force)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::SetEnabled(const char* name, bool enabled)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::StartSession(const char* login)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::RegisterEvent(const BMessenger& source, const char* name,
	uint32 flags)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::UnregisterEvent(const BMessenger& source, const char* name)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::NotifyEvent(const BMessenger& source, const char* name)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::ResetStickyEvent(const BMessenger& source, const char* name)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetTargets(BStringList& targets)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetTargetInfo(const char* name, BMessage& info)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetJobs(const char* target, BStringList& jobs)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetJobInfo(const char* name, BMessage& info)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetLog(BMessage& info)
{
	return B_NOT_SUPPORTED;
}


status_t
BLaunchRoster::GetLog(const BMessage& filter, BMessage& info)
{
	return B_NOT_SUPPORTED;
}
