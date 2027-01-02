/*
 * The monitors app_server shows: where each stands and how large its
 * picture is.
 */


#include "MonitorLayout.h"

#include <AppServerLink.h>
#include <ServerProtocol.h>


static const int32 kMaxMonitors = 8;


std::vector<MonitorInfo>
get_monitors()
{
	std::vector<MonitorInfo> monitors;
	BPrivate::AppServerLink link;
	link.StartMessage(AS_GET_MONITOR_LAYOUT);
	status_t status;
	int32 count;
	if (link.FlushWithReply(status) != B_OK || status != B_OK
		|| link.Read<int32>(&count) != B_OK || count < 0
		|| count > kMaxMonitors)
		return monitors;

	for (int32 i = 0; i < count; i++) {
		MonitorInfo one;
		if (link.ReadString(one.id) != B_OK
			|| link.ReadString(one.label) != B_OK
			|| link.Read<BRect>(&one.frame) != B_OK
			|| link.Read<int32>(&one.width) != B_OK
			|| link.Read<int32>(&one.height) != B_OK
			|| link.Read<float>(&one.zoom) != B_OK)
			return std::vector<MonitorInfo>();
		monitors.push_back(one);
	}
	return monitors;
}


status_t
set_monitors(const std::vector<MonitorInfo>& monitors)
{
	BPrivate::AppServerLink link;
	link.StartMessage(AS_SET_MONITOR_LAYOUT);
	link.Attach<int32>(monitors.size());
	for (const MonitorInfo& one : monitors) {
		link.AttachString(one.id.String());
		link.Attach<BPoint>(one.frame.LeftTop());
		link.Attach<float>(one.zoom);
	}
	status_t status;
	status_t sent = link.FlushWithReply(status);
	return sent != B_OK ? sent : status;
}
