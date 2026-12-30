/*
 * net_server for Kanso. It answers the messages in <NetServer.h> on the
 * abstract service socket from IPC_TRANSPORT section 4, and it applies
 * interface settings through libnetapi. It is not a BApplication.
 */
#ifndef KANSO_NET_SERVER_APP_H
#define KANSO_NET_SERVER_APP_H

#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <Message.h>
#include <NetworkSettings.h>
#include <SupportDefs.h>

#include "linux/NetworkSink.h"

class AutoconfigLooper;
class BMessage;


class NetServer : public kanso::NetworkEventSink {
public:
								NetServer();
								~NetServer();

			status_t			StartService();
			void				StopService();
			status_t			Run();
			status_t			Handle(BMessage& message, BMessage* reply);

	virtual	void				Deliver(const BMessage& event);

private:
			bool				ConfigureAllowed() const;
			void				AcceptLoop();
			void				Consider(const char* name);
			void				EnsureLoopback();
			void				StartDhcp(const char* device);
			void				StopDhcp(const char* device);
			void				StopAllDhcp();
			status_t			ConfigureInterface(BMessage& message,
									bool& startDhcp, std::string& stopDevice);
			status_t			SetInterface(BMessage& message,
									std::string& device);
			status_t			ForgetInterface(const char* name,
									std::string& device);
			status_t			ConfigureResolver(BMessage& message);
			void				AdoptResolver(const std::string& except);
			status_t			WriteResolver();
			void				DropResolver(const char* device);
			status_t			JoinNetwork(BMessage& message);
			status_t			LeaveNetwork(BMessage& message);
			status_t			AutoJoin(BMessage& message);
			status_t			AddLinkLocal(const char* device);
			status_t			EnableAcceptRa(const char* device);

			BNetworkKit::BNetworkSettings
								fSettings;
			std::recursive_mutex
								fLock;
			std::map<std::string, AutoconfigLooper*>
								fLoopers;
			// Interfaces without settings that this server runs DHCP on.
			std::set<std::string>
								fAutoDevices;
			// What each interface said about name servers, first one first.
			std::vector<std::pair<std::string, BMessage> >
								fResolvers;
			std::thread			fAcceptThread;
			int					fListen;
			bool				fStopAccept;
			bool				fMonitoring;
};

#endif
