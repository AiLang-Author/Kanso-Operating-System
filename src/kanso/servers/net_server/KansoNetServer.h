/*
 * net_server for Kanso. It answers the messages in <NetServer.h> on the
 * abstract service socket from IPC_TRANSPORT section 4, and it applies
 * interface settings through libnetapi. It is not a BApplication.
 */
#ifndef KANSO_NET_SERVER_APP_H
#define KANSO_NET_SERVER_APP_H

#include <atomic>
#include <map>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/types.h>

#include <Message.h>
#include <NetworkSettings.h>
#include <SupportDefs.h>

#include "FenceRefresh.h"
#include "NetworkTime.h"
#include "WifiNetworks.h"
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
			// from is the account that sent it, root for this process.
			status_t			Handle(BMessage& message, BMessage* reply,
									uid_t from = 0);
			void				FollowSession();

	virtual	void				Deliver(const BMessage& event);

private:
			bool				ConfigureAllowed() const;
			void				AcceptLoop();
			void				Consider(const char* name);
			void				EnsureLoopback();
			void				ReadAutoDevices();
			void				SetAutoDevice(const char* name,
									bool automatic);
			void				StartDhcp(const char* device);
			void				StopDhcp(const char* device);
			void				StopAllDhcp();
			status_t			ConfigureInterface(BMessage& message,
									bool& startDhcp, std::string& stopDevice);
			status_t			SetInterface(BMessage& message,
									std::string& device);
			status_t			ForgetInterface(const char* name,
									std::string& device);
			status_t			SetNameServers(BMessage& message);
			bool				MayConfigure(uint32 what, uid_t from);
			void				ReadInterfaces();
			void				ReadTime();
			status_t			SetTime(BMessage& message);
			void				EnsureResolver(const char* device);
			status_t			ConfigureResolver(BMessage& message);
			void				AdoptResolver(const std::string& except);
			status_t			WriteResolver();
			void				DropResolver(const char* device);
			status_t			JoinNetwork(BMessage& message, uid_t from,
									BMessage& reply);
			status_t			LeaveNetwork(BMessage& message);
			status_t			SavePassword(BMessage& message, uid_t from);
			status_t			Forget(BMessage& message, uid_t from);
			status_t			QueryWireless(BMessage& message,
									BMessage& reply);
			status_t			SetPolicy(BMessage& message, uid_t from);
			void				AddPolicy(BMessage& reply);
			bool				RulesFor(uid_t from,
									kanso::NetworkRules* rules);
			void				ResetRules();
			bool				ReadRules(uid_t uid);
			void				ApplyRules(bool reload);
			bool				AdapterWaits(const char* name);
			void				Answer(int client, BMessage& message,
									uid_t from);
			void				StartJoin(int client, const BMessage& message,
									uid_t from);
			void				CancelJoin();
			status_t			AddLinkLocal(const char* device);
			status_t			EnableAcceptRa(const char* device);
			status_t			DisableAcceptRa(const char* device);
			bool				SessionAllowsNetwork() const;
			status_t			FindInterfaceSettings(const char* name,
									BMessage& settings);
			void				RaiseWired(const char* name);
			void				RaiseLinks();
			void				Quiesce(const char* name);
			void				QuiesceAll();
			void				ClearResolvers();

			BNetworkKit::BNetworkSettings
								fSettings;
			std::recursive_mutex
								fLock;
			std::map<std::string, AutoconfigLooper*>
								fLoopers;
			// Interfaces without settings that this server runs DHCP on.
			std::set<std::string>
								fAutoDevices;
			FenceRefresh		fFence;
			kanso::NetworkTime	fTime;
			// What each interface said about name servers, first one first.
			std::vector<std::pair<std::string, BMessage> >
								fResolvers;
			std::thread			fAcceptThread;
			int					fListen;
			bool				fStopAccept;
			bool				fMonitoring;
			// Set once FollowSession has applied a presence reading.
			bool				fPresenceKnown;
			// The last reading: somebody signed in, or the one-time window.
			bool				fSessionUp;
			// The account that reading belonged to. 0 is nobody.
			uid_t				fSessionUid;

			// Under fLock: who may use which network, and for whom that was
			// read.
			kanso::NetworkRules	fRules;
			uid_t				fRulesUid;
			// FollowSession's alone: when to ask the database again.
			time_t				fRulesRetry;
			int					fRulesDelay;
			bool				fImported;
			bool				fInterfacesRead;

			// A join waits up to 12 seconds, so it has a thread. One at a
			// time.
			std::mutex			fJoinLock;
			std::thread			fJoinThread;
			std::atomic<bool>	fJoinBusy;
			std::atomic<bool>	fJoinCancel;
};

#endif
