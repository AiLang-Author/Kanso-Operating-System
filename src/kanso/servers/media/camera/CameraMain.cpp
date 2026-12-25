// kanso-camera is the camera's door for jailed apps and for every client
// that needs the grant, the indicator and revoke. It runs in the session
// scope as the signed-in account, who owns /dev/video* while on the glass.
// Socket \0kanso/system/service/media_camera, one text line per datagram:
//   LIST
//   OPEN <id> <width> <height> <fps>   [a forwarded consumer pidfd]
//   CLOSE [<id>]
//   REVOKE
// LIST ends with END. OPEN replies "OK <w> <h> <fps> <slots>" and passes
// the memfd and the eventfd. A refusal is "ERR <reason>" and no fds.
// \0kanso/system/service/media_camera_status answers WATCH with the open
// streams and no frames.
// OPEN and REVOKE ask FileTree with CAPCHECK (Identity.h). A service that
// opens for another process (media_server for a native app) sends that
// process's pidfd with OPEN; FileTree accepts it only from a system
// service. This program does not open Postgres and keeps no program table.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "Capture.h"
#include "Identity.h"
#include "ServiceFd.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace {

volatile sig_atomic_t gStop = 0;

void
on_signal(int)
{
	gStop = 1;
}

struct Stream {
	std::string principal;
	std::string exe;
	std::string deviceId;
	int refs = 0;
	uint32_t fps = 0;
	std::unique_ptr<kanso::camera::Ring> ring;
	kanso::camera::Feed* feed = nullptr;
};

struct Client {
	int fd = -1;
	int pidfd = -1;
	// A pidfd the peer sent with a request: the consumer it opens for.
	int consumer_pidfd = -1;
	kanso::camera::PeerIdentity id;
	bool statusOnly = false;
	std::vector<std::string> holds;
};

struct Server {
	std::vector<kanso::camera::CameraDevice> devices;
	std::vector<Stream> streams;
	std::vector<Client> clients;
};

void
send_text(int fd, const std::string& text)
{
	if (fd < 0 || text.empty())
		return;
	send(fd, text.data(), text.size(), MSG_NOSIGNAL);
}

void
reply_err(int fd, const char* reason)
{
	char buf[160];
	snprintf(buf, sizeof(buf), "ERR %s\n", reason);
	send_text(fd, buf);
}

int
find_stream(Server* server, const std::string& principal, const std::string& id)
{
	for (size_t i = 0; i < server->streams.size(); i++) {
		if (server->streams[i].principal == principal
			&& server->streams[i].deviceId == id)
			return static_cast<int>(i);
	}
	return -1;
}

void
drop_stream(Server* server, int index)
{
	Stream& stream = server->streams[static_cast<size_t>(index)];
	kanso::camera::Feed* feed = stream.feed;
	kanso::camera::feed_remove_ring(feed, stream.ring.get());
	if (kanso::camera::feed_ring_count(feed) == 0)
		kanso::camera::feed_stop(feed);
	server->streams.erase(server->streams.begin() + index);
}

bool
release_one(Server* server, Client* client, const std::string& id)
{
	std::vector<std::string>::iterator it = std::find(
		client->holds.begin(), client->holds.end(), id);
	if (it == client->holds.end())
		return false;
	client->holds.erase(it);
	int index = find_stream(server, client->id.principal, id);
	if (index < 0)
		return true;
	Stream& stream = server->streams[static_cast<size_t>(index)];
	stream.refs--;
	if (stream.refs <= 0) {
		fprintf(stderr, "kanso-camera: close %s for %s\n", id.c_str(),
			client->id.principal.c_str());
		drop_stream(server, index);
	}
	return true;
}

void
release_all(Server* server, Client* client)
{
	while (!client->holds.empty()) {
		std::string id = client->holds.back();
		if (!release_one(server, client, id))
			client->holds.pop_back();
	}
}

void
drop_client(Server* server, int index)
{
	Client& client = server->clients[static_cast<size_t>(index)];
	release_all(server, &client);
	if (client.fd >= 0)
		close(client.fd);
	if (client.pidfd >= 0)
		close(client.pidfd);
	if (client.consumer_pidfd >= 0)
		close(client.consumer_pidfd);
	server->clients.erase(server->clients.begin() + index);
}

bool
send_open(int fd, const kanso::camera::Ring& ring, uint32_t fps)
{
	if (ring.header == nullptr)
		return false;
	char text[128];
	snprintf(text, sizeof(text), "OK %u %u %u %u\n", ring.header->width,
		ring.header->height, fps, ring.header->slot_count);
	int fds[2];
	fds[0] = dup(ring.memfd);
	fds[1] = dup(ring.eventfd);
	if (fds[0] < 0 || fds[1] < 0) {
		if (fds[0] >= 0)
			close(fds[0]);
		if (fds[1] >= 0)
			close(fds[1]);
		return false;
	}
	int rc = kanso::media::service_send_fds(fd, text, strlen(text), fds, 2);
	close(fds[0]);
	close(fds[1]);
	return rc == 0;
}

void
handle_list(Server* server, Client* client)
{
	std::string text;
	for (const kanso::camera::CameraDevice& device : server->devices) {
		text += "DEV ";
		text += device.id;
		text += " ";
		text += device.name;
		text += "\n";
		for (const kanso::camera::CameraMode& mode : device.modes) {
			char row[160];
			snprintf(row, sizeof(row), "MODE %s %s %u %u %u\n",
				device.id.c_str(), kanso::camera::fourcc_name(mode.fourcc),
				mode.width, mode.height, mode.fps);
			text += row;
		}
	}
	text += "END\n";
	send_text(client->fd, text);
}

void
handle_watch(Server* server, Client* client)
{
	std::string text;
	for (const Stream& stream : server->streams) {
		uint32_t width = stream.ring != nullptr && stream.ring->header != nullptr
			? stream.ring->header->width : 0;
		uint32_t height = stream.ring != nullptr && stream.ring->header != nullptr
			? stream.ring->header->height : 0;
		char row[256];
		snprintf(row, sizeof(row), "STREAM %s %s %u %u %u %d\n",
			stream.principal.c_str(), stream.deviceId.c_str(), width, height,
			stream.fps, stream.refs);
		text += row;
	}
	text += "END\n";
	send_text(client->fd, text);
}

const kanso::camera::CameraDevice*
find_device(Server* server, const std::string& id)
{
	for (const kanso::camera::CameraDevice& device : server->devices) {
		if (device.id == id)
			return &device;
	}
	return nullptr;
}

kanso::camera::Feed*
feed_for(Server* server, const std::string& id)
{
	for (const Stream& stream : server->streams) {
		if (stream.deviceId == id)
			return stream.feed;
	}
	return nullptr;
}

void
refuse_open(Client* client, const char* why)
{
	const std::string& who = client->id.principal.empty()
		? client->id.exe : client->id.principal;
	fprintf(stderr, "kanso-camera: refused OPEN for %s: %s\n",
		who.c_str(), why);
	reply_err(client->fd, why);
}

void
handle_open(Server* server, Client* client, const std::string& line)
{
	// Asked on every OPEN: a grant can change between two requests.
	const char* why = nullptr;
	std::string principal;
	if (!kanso::camera::capcheck(client->pidfd, client->consumer_pidfd,
			&principal, &why)) {
		if (!principal.empty())
			client->id.principal = principal;
		refuse_open(client, why != nullptr ? why : "not granted");
		return;
	}
	if (!client->id.principal.empty() && client->id.principal != principal) {
		refuse_open(client, "principal changed");
		return;
	}
	client->id.principal = principal;
	client->id.open_allowed = true;
	char id[80];
	unsigned width = 0;
	unsigned height = 0;
	unsigned fps = 0;
	if (sscanf(line.c_str(), "OPEN %79s %u %u %u", id, &width, &height, &fps) != 4) {
		refuse_open(client, "bad request");
		return;
	}
	if (client->holds.size() >= 8) {
		refuse_open(client, "busy");
		return;
	}
	// No webcam in the guest. The env is not in the service seed, so a
	// production camera never takes this path. The id is not a device node.
	const char* fixture_env = getenv("KANSO_CAMERA_FIXTURE");
	bool fixture = fixture_env != nullptr && fixture_env[0] != '\0'
		&& strcmp(id, "fixture") == 0;
	const kanso::camera::CameraDevice* device = nullptr;
	if (!fixture) {
		device = find_device(server, id);
		if (device == nullptr) {
			refuse_open(client, "no camera");
			return;
		}
	}
	int existing = find_stream(server, client->id.principal, id);
	if (existing >= 0) {
		Stream& stream = server->streams[static_cast<size_t>(existing)];
		if (stream.refs >= 8) {
			refuse_open(client, "busy");
			return;
		}
		stream.refs++;
		client->holds.push_back(id);
		if (stream.ring == nullptr || !send_open(client->fd, *stream.ring, stream.fps)) {
			release_one(server, client, id);
			reply_err(client->fd, "open failed");
		}
		return;
	}
	bool created = false;
	kanso::camera::Feed* feed = feed_for(server, id);
	if (feed == nullptr) {
		const char* why = nullptr;
		if (fixture) {
			kanso::camera::CameraMode mode;
			mode.width = width == 0 ? 320 : width;
			mode.height = height == 0 ? 240 : height;
			mode.fps = fps == 0 ? 30 : fps;
			feed = kanso::camera::feed_fixture(mode);
			if (feed == nullptr) {
				refuse_open(client, "bad size");
				return;
			}
		} else {
			const kanso::camera::CameraMode* want = kanso::camera::choose_mode(
				*device, width, height, fps);
			if (want == nullptr) {
				refuse_open(client, "no camera");
				return;
			}
			feed = kanso::camera::feed_start(device->node, *want, &why);
			if (feed == nullptr) {
				refuse_open(client, why != nullptr ? why : "open failed");
				return;
			}
		}
		created = true;
	}
	const kanso::camera::CameraMode* actual = kanso::camera::feed_mode(feed);
	why = nullptr;
	std::unique_ptr<kanso::camera::Ring> ring(new kanso::camera::Ring());
	if (actual == nullptr || !kanso::camera::ring_create(ring.get(), *actual, &why)) {
		if (created)
			kanso::camera::feed_stop(feed);
		refuse_open(client, why != nullptr ? why : "open failed");
		return;
	}
	// The ring object stays on the heap. Moving the stream does not move it,
	// so the capture thread's pointer remains valid.
	kanso::camera::Ring* stable = ring.get();
	Stream fresh;
	fresh.principal = client->id.principal;
	fresh.exe = client->id.exe;
	fresh.deviceId = id;
	fresh.refs = 1;
	fresh.fps = actual->fps;
	fresh.feed = feed;
	fresh.ring = std::move(ring);
	fprintf(stderr, "kanso-camera: open %s %s %ux%u %u for %s\n", id,
		kanso::camera::fourcc_name(actual->fourcc),
		stable->header->width, stable->header->height, fresh.fps,
		fresh.principal.c_str());
	server->streams.push_back(std::move(fresh));
	kanso::camera::feed_add_ring(feed, stable);
	client->holds.push_back(id);
	if (!send_open(client->fd, *stable, server->streams.back().fps)) {
		release_one(server, client, id);
		reply_err(client->fd, "open failed");
	}
}

void
handle_close(Server* server, Client* client, const std::string& line)
{
	if (line == "CLOSE") {
		release_all(server, client);
		send_text(client->fd, "OK closed\n");
		return;
	}
	char id[80];
	if (sscanf(line.c_str(), "CLOSE %79s", id) != 1) {
		reply_err(client->fd, "bad request");
		return;
	}
	if (!release_one(server, client, id)) {
		reply_err(client->fd, "no stream");
		return;
	}
	send_text(client->fd, "OK closed\n");
}

void
handle_revoke(Server* server, Client* client)
{
	// REVOKE means "re-check now". Media runs as the account, and the line
	// names no app, so any session peer may send it.
	std::vector<int> drop;
	for (size_t i = 0; i < server->clients.size(); i++) {
		Client& other = server->clients[i];
		if (other.holds.empty())
			continue;
		const char* why = nullptr;
		if (!kanso::camera::recheck_peer(other.pidfd, other.consumer_pidfd,
				&why)) {
			fprintf(stderr, "kanso-camera: revoke %s: %s\n",
				other.id.principal.c_str(), why != nullptr ? why : "revoked");
			drop.push_back(static_cast<int>(i));
		}
	}
	send_text(client->fd, "OK revoked\n");
	for (size_t n = drop.size(); n > 0; n--)
		drop_client(server, drop[n - 1]);
}

void
handle_line(Server* server, Client* client, const std::string& line)
{
	if (client->statusOnly) {
		if (line == "WATCH" || line == "SNAP")
			handle_watch(server, client);
		else
			reply_err(client->fd, "bad request");
		return;
	}
	if (line == "LIST")
		handle_list(server, client);
	else if (line.compare(0, 5, "OPEN ") == 0)
		handle_open(server, client, line);
	else if (line == "CLOSE" || line.compare(0, 6, "CLOSE ") == 0)
		handle_close(server, client, line);
	else if (line == "REVOKE")
		handle_revoke(server, client);
	else if (line == "WATCH" || line == "SNAP")
		handle_watch(server, client);
	else
		reply_err(client->fd, "bad request");
}

// The descriptors a request carried. The first is stored in *first. The
// rest are closed. MSG_CTRUNC closes whatever arrived and returns -1.
int
collect_rights(struct msghdr* msg, int* first)
{
	*first = -1;
	if ((msg->msg_flags & MSG_CTRUNC) != 0) {
		for (struct cmsghdr* cm = CMSG_FIRSTHDR(msg); cm != nullptr;
				cm = CMSG_NXTHDR(msg, cm)) {
			if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
				continue;
			size_t count = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
			for (size_t i = 0; i < count; i++) {
				int fd = -1;
				memcpy(&fd, CMSG_DATA(cm) + i * sizeof(int), sizeof(int));
				if (fd >= 0)
					close(fd);
			}
		}
		return -1;
	}
	int count = 0;
	for (struct cmsghdr* cm = CMSG_FIRSTHDR(msg); cm != nullptr;
			cm = CMSG_NXTHDR(msg, cm)) {
		if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
			continue;
		size_t n = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		for (size_t i = 0; i < n; i++) {
			int fd = -1;
			memcpy(&fd, CMSG_DATA(cm) + i * sizeof(int), sizeof(int));
			if (fd < 0)
				continue;
			if (count == 0)
				*first = fd;
			else
				close(fd);
			count++;
		}
	}
	return count;
}

bool
handle_readable(Server* server, int index)
{
	Client& client = server->clients[static_cast<size_t>(index)];
	char buf[512];
	struct iovec iov;
	iov.iov_base = buf;
	iov.iov_len = sizeof(buf) - 1;
	alignas(struct cmsghdr) char control[CMSG_SPACE(4 * sizeof(int))];
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	ssize_t n = recvmsg(client.fd, &msg, MSG_CMSG_CLOEXEC);
	if (n == 0)
		return false;
	if (n < 0)
		return errno == EINTR || errno == EAGAIN;
	int passed = -1;
	int nfds = collect_rights(&msg, &passed);
	buf[n] = '\0';
	std::string line(buf, static_cast<size_t>(n));
	while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
		line.pop_back();
	bool open = line.compare(0, 5, "OPEN ") == 0;
	if (open && (nfds < 0 || nfds > 1)) {
		if (passed >= 0)
			close(passed);
		refuse_open(&client, "bad request");
		return true;
	}
	if (open) {
		if (client.consumer_pidfd >= 0)
			close(client.consumer_pidfd);
		client.consumer_pidfd = nfds == 1 ? passed : -1;
	} else if (passed >= 0) {
		close(passed);
	}
	if (line.empty()) {
		reply_err(client.fd, "bad request");
		return true;
	}
	handle_line(server, &client, line);
	return true;
}

// Closing with the request still queued makes the client see ECONNRESET
// and miss the ERR line. Read that one datagram first.
void
refuse_fd(int fd, const char* reason)
{
	char dump[512];
	ssize_t n = recv(fd, dump, sizeof(dump), 0);
	if (n < 0 && errno == EINTR)
		recv(fd, dump, sizeof(dump), 0);
	reply_err(fd, reason);
	close(fd);
}

void
accept_client(Server* server, int listenFd, bool statusOnly)
{
	if (server->clients.size() >= 32) {
		int fd = accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
		if (fd >= 0)
			refuse_fd(fd, "busy");
		return;
	}
	int fd = accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
	if (fd < 0)
		return;
	int pidfd = -1;
	Client client;
	const char* why = nullptr;
	if (!kanso::camera::identify_peer(fd, &pidfd, &client.id, &why)) {
		fprintf(stderr, "kanso-camera: refused connection: %s\n",
			why != nullptr ? why : "peer refused");
		refuse_fd(fd, "peer");
		return;
	}
	client.fd = fd;
	client.pidfd = pidfd;
	client.statusOnly = statusOnly;
	server->clients.push_back(std::move(client));
}

void
rescan(Server* server)
{
	std::vector<kanso::camera::CameraDevice> next;
	if (!kanso::camera::scan_devices(server->devices, &next))
		return;
	for (const kanso::camera::CameraDevice& device : next) {
		bool known = false;
		for (const kanso::camera::CameraDevice& old : server->devices) {
			if (old.id == device.id)
				known = true;
		}
		if (!known) {
			fprintf(stderr, "kanso-camera: camera %s at %s\n",
				device.id.c_str(), device.node.c_str());
		}
	}
	server->devices.swap(next);
}

void
reap(Server* server)
{
	size_t i = 0;
	while (i < server->streams.size()) {
		kanso::camera::Feed* feed = server->streams[i].feed;
		if (!kanso::camera::feed_failed(feed)) {
			i++;
			continue;
		}
		std::string id = server->streams[i].deviceId;
		fprintf(stderr, "kanso-camera: capture ended for %s\n", id.c_str());
		kanso::camera::feed_stop(feed);
		for (int j = static_cast<int>(server->streams.size()) - 1; j >= 0; j--) {
			if (server->streams[static_cast<size_t>(j)].feed != feed)
				continue;
			std::string deviceId = server->streams[static_cast<size_t>(j)].deviceId;
			for (Client& other : server->clients) {
				other.holds.erase(std::remove(other.holds.begin(),
					other.holds.end(), deviceId), other.holds.end());
			}
			server->streams.erase(server->streams.begin() + j);
		}
		i = 0;
	}
}

void
drain_inotify(int notify)
{
	char buf[512];
	for (;;) {
		ssize_t n = read(notify, buf, sizeof(buf));
		if (n < 0)
			break;
	}
}

}  // namespace

int
main()
{
	signal(SIGPIPE, SIG_IGN);
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = on_signal;
	sigaction(SIGTERM, &action, nullptr);
	sigaction(SIGINT, &action, nullptr);

	int camera = kanso::media::service_listen_system("media_camera");
	int status = kanso::media::service_listen_system("media_camera_status");
	if (camera < 0 || status < 0) {
		fprintf(stderr, "kanso-camera: listen failed: %s\n", strerror(errno));
		if (camera >= 0)
			close(camera);
		if (status >= 0)
			close(status);
		return 1;
	}
	int notify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (notify >= 0 && inotify_add_watch(notify, "/dev",
		IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO) < 0) {
		close(notify);
		notify = -1;
	}

	Server server;
	rescan(&server);
	fprintf(stderr, "kanso-camera: listening, %u camera%s\n",
		static_cast<unsigned>(server.devices.size()),
		server.devices.size() == 1 ? "" : "s");

	int ticks = 0;
	while (gStop == 0) {
		reap(&server);
		std::vector<pollfd> pfds;
		pollfd cameraPoll;
		cameraPoll.fd = camera;
		cameraPoll.events = POLLIN;
		cameraPoll.revents = 0;
		pfds.push_back(cameraPoll);
		pollfd statusPoll;
		statusPoll.fd = status;
		statusPoll.events = POLLIN;
		statusPoll.revents = 0;
		pfds.push_back(statusPoll);
		size_t notifySlot = 0;
		if (notify >= 0) {
			pollfd notifyPoll;
			notifyPoll.fd = notify;
			notifyPoll.events = POLLIN;
			notifyPoll.revents = 0;
			notifySlot = pfds.size();
			pfds.push_back(notifyPoll);
		}
		size_t clientBase = pfds.size();
		for (const Client& client : server.clients) {
			pollfd clientPoll;
			clientPoll.fd = client.fd;
			clientPoll.events = POLLIN;
			clientPoll.revents = 0;
			pfds.push_back(clientPoll);
		}
		int pr = poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 500);
		if (pr < 0 && errno == EINTR)
			continue;
		if (++ticks >= 4) {
			ticks = 0;
			rescan(&server);
		}
		if (notify >= 0 && (pfds[notifySlot].revents & POLLIN) != 0) {
			drain_inotify(notify);
			rescan(&server);
		}
		if ((pfds[0].revents & POLLIN) != 0)
			accept_client(&server, camera, false);
		if ((pfds[1].revents & POLLIN) != 0)
			accept_client(&server, status, true);
		for (size_t i = 0; i < server.clients.size();) {
			short ev = pfds[clientBase + i].revents;
			if ((ev & (POLLIN | POLLHUP | POLLERR)) == 0) {
				i++;
				continue;
			}
			size_t before = server.clients.size();
			if (!handle_readable(&server, static_cast<int>(i))) {
				drop_client(&server, static_cast<int>(i));
				break;
			}
			// REVOKE can drop other clients. The poll set no longer matches.
			if (server.clients.size() != before)
				break;
			i++;
		}
	}

	fprintf(stderr, "kanso-camera: stopping\n");
	while (!server.clients.empty())
		drop_client(&server, static_cast<int>(server.clients.size()) - 1);
	while (!server.streams.empty()) {
		kanso::camera::Feed* feed = server.streams.back().feed;
		kanso::camera::feed_remove_ring(feed, server.streams.back().ring.get());
		bool last = kanso::camera::feed_ring_count(feed) == 0;
		server.streams.pop_back();
		if (last)
			kanso::camera::feed_stop(feed);
	}
	if (notify >= 0)
		close(notify);
	close(camera);
	close(status);
	return 0;
}
