#include "Helper.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

int
ConnectHelper(std::string *error)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		if (error != nullptr)
			*error = "the install helper is not running";
		return -1;
	}
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	static const char kName[] = "kanso/kpac";
	addr.sun_path[0] = '\0';
	memcpy(addr.sun_path + 1, kName, sizeof(kName) - 1);
	socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path)
		+ 1 + sizeof(kName) - 1);
	if (connect(fd, (struct sockaddr *)&addr, len) != 0) {
		close(fd);
		if (error != nullptr)
			*error = "the install helper is not running";
		return -1;
	}
	return fd;
}

int
SendAll(int fd, const char *buf, size_t n, const std::vector<int> &fds)
{
	struct iovec iov;
	iov.iov_base = (void *)buf;
	iov.iov_len = n;
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	size_t fd_bytes = sizeof(int) * fds.size();
	std::vector<char> control(CMSG_SPACE(fd_bytes), 0);
	if (!fds.empty()) {
		msg.msg_control = control.data();
		msg.msg_controllen = control.size();
		struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		cmsg->cmsg_len = CMSG_LEN(fd_bytes);
		memcpy(CMSG_DATA(cmsg), fds.data(), fd_bytes);
	}
	size_t off = 0;
	while (off < n) {
		iov.iov_base = (void *)(buf + off);
		iov.iov_len = n - off;
		ssize_t wrote = sendmsg(fd, &msg, MSG_NOSIGNAL);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (wrote == 0)
			return -1;
		off += (size_t)wrote;
		msg.msg_control = nullptr;
		msg.msg_controllen = 0;
	}
	return 0;
}

int
ReadReply(int fd, std::string *text)
{
	text->clear();
	char buf[4096];
	while (text->size() < 1024u * 1024u) {
		ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			break;
		text->append(buf, (size_t)n);
		size_t mark = text->find("\x1eSTATUS ");
		if (mark != std::string::npos) {
			size_t nl = text->find('\n', mark);
			if (nl != std::string::npos)
				break;
		}
	}
	return 0;
}

int
ParseStatus(const std::string &text, HelperResult *out)
{
	size_t mark = text.rfind("\x1eSTATUS ");
	if (mark == std::string::npos)
		return -1;
	const char *p = text.c_str() + mark + 8;
	char *end = nullptr;
	long status = strtol(p, &end, 10);
	if (end == p || *end != '\n')
		return -1;
	out->status = (int)status;
	size_t line_end = text.find('\n');
	if (line_end == std::string::npos || line_end > mark)
		out->line.clear();
	else
		out->line = text.substr(0, line_end);
	return 0;
}

void
ParseInstalled(const std::string &text, size_t mark,
	std::vector<InstalledPackage> *rows)
{
	size_t i = 0;
	while (i < mark) {
		size_t end = text.find('\n', i);
		if (end == std::string::npos || end > mark)
			break;
		std::string line = text.substr(i, end - i);
		i = end + 1;
		if (line.empty())
			continue;
		InstalledPackage row;
		size_t t1 = line.find('\t');
		size_t t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
		size_t t3 = t2 == std::string::npos ? t2 : line.find('\t', t2 + 1);
		if (t1 == std::string::npos || t2 == std::string::npos
			|| t3 == std::string::npos)
			continue;
		row.name = line.substr(0, t1);
		row.version = line.substr(t1 + 1, t2 - t1 - 1);
		row.trust = line.substr(t2 + 1, t3 - t2 - 1);
		size_t t4 = line.find('\t', t3 + 1);
		if (t4 == std::string::npos) {
			row.installed_by = line.substr(t3 + 1);
		} else {
			row.installed_by = line.substr(t3 + 1, t4 - t3 - 1);
			if (t4 + 1 < line.size())
				row.category = line.substr(t4 + 1);
		}
		if (!row.name.empty())
			rows->push_back(row);
	}
}

// Send one request and read the answer. 0 when an answer arrived.
int
Ask(const char *request, const std::vector<int> &fds, std::string *text,
	HelperResult *out)
{
	if (out == nullptr)
		return -1;
	out->status = -1;
	out->line.clear();
	out->installed.clear();
	std::string error;
	int fd = ConnectHelper(&error);
	if (fd < 0) {
		out->line = error;
		return -1;
	}
	int rc = SendAll(fd, request, strlen(request), fds);
	if (rc == 0)
		rc = ReadReply(fd, text);
	close(fd);
	if (rc != 0)
		out->line = "the install helper did not answer";
	return rc;
}

int
Exchange(const char *request, int pkg_fd, bool list, HelperResult *out)
{
	std::vector<int> fds;
	if (pkg_fd >= 0)
		fds.push_back(pkg_fd);
	std::string text;
	if (Ask(request, fds, &text, out) != 0)
		return -1;
	if (ParseStatus(text, out) != 0) {
		out->status = -1;
		out->line = "the install helper did not answer";
		return -1;
	}
	if (list) {
		size_t mark = text.rfind("\x1eSTATUS ");
		ParseInstalled(text, mark, &out->installed);
	}
	return 0;
}

}  // namespace

int
HelperAccepts(const char *user, const char *pass, const char *name)
{
	if (user == nullptr || pass == nullptr)
		return 0;
	size_t ulen = strlen(user);
	if (ulen < 1 || ulen > 32)
		return 0;
	for (size_t i = 0; i < ulen; i++) {
		unsigned char c = (unsigned char)user[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
				|| (c >= '0' && c <= '9') || c == '_'))
			return 0;
	}
	size_t plen = strlen(pass);
	if (plen < 1 || plen > 128)
		return 0;
	if (strchr(pass, '\n') != nullptr || strchr(pass, '\r') != nullptr)
		return 0;
	if (name == nullptr)
		return 1;
	size_t nlen = strlen(name);
	if (nlen < 1 || nlen > 128)
		return 0;
	unsigned char first = (unsigned char)name[0];
	if (!((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z')
			|| (first >= '0' && first <= '9')))
		return 0;
	for (size_t i = 1; i < nlen; i++) {
		unsigned char c = (unsigned char)name[i];
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '_' || c == '.' || c == ':'
			|| c == '/' || c == '+' || c == '-')
			continue;
		return 0;
	}
	return 1;
}

int
HelperList(HelperResult *out)
{
	return Exchange("LIST\n", -1, true, out);
}

int
HelperInstall(const char *user, const char *pass, int pkg_fd,
	HelperResult *out)
{
	if (user == nullptr || pass == nullptr || pkg_fd < 0)
		return -1;
	if (!HelperAccepts(user, pass, nullptr)) {
		if (out != nullptr)
			out->line = "The name or password is not valid";
		return -1;
	}
	char request[512];
	int n = snprintf(request, sizeof(request), "INSTALL %s\nPASS %s\n",
		user, pass);
	int rc = -1;
	if (n > 0 && (size_t)n < sizeof(request))
		rc = Exchange(request, pkg_fd, false, out);
	explicit_bzero(request, sizeof(request));
	return rc;
}

int
HelperApplyReply(const std::string &text, HelperResult *out)
{
	if (out == nullptr)
		return -1;
	if (ParseStatus(text, out) == 0)
		return 0;
	out->status = -1;
	out->line = "the install helper did not answer";
	bool ok = false;
	size_t i = 0;
	while (i < text.size()) {
		size_t end = text.find('\n', i);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(i, end - i);
		i = end + 1;
		if (line.compare(0, 6, "ERROR ") == 0) {
			out->line = line.substr(6);
			return 0;
		}
		if (line.compare(0, 5, "NEED ") == 0) {
			out->line = "It also needs " + line.substr(5)
				+ ". Try again when the catalog is up to date";
			return 0;
		}
		if (line == "OK")
			ok = true;
	}
	if (!ok)
		return -1;
	out->status = 0;
	out->line.clear();
	return 0;
}

int
HelperApply(const char *user, const char *pass, const char *name,
	bool update, const std::vector<int> &fds, HelperResult *out)
{
	if (out == nullptr || name == nullptr || fds.empty())
		return -1;
	if (!HelperAccepts(user, pass, name)) {
		out->line = "The name or password is not valid";
		return -1;
	}
	char request[512];
	int n = snprintf(request, sizeof(request),
		"APPLY %s\nPASS %s\nJOB %s %s\nFILES %zu\n", user, pass,
		update ? "update" : "install", name, fds.size());
	int rc = -1;
	std::string text;
	if (n > 0 && (size_t)n < sizeof(request))
		rc = Ask(request, fds, &text, out);
	explicit_bzero(request, sizeof(request));
	if (rc != 0)
		return -1;
	return HelperApplyReply(text, out);
}

int
HelperSystemPlan(const char *user, int pkg_fd, HelperResult *out)
{
	if (out == nullptr || !HelperAccepts(user, "-", nullptr))
		return -1;
	std::vector<int> fds;
	if (pkg_fd >= 0)
		fds.push_back(pkg_fd);
	std::string text;
	std::string request = std::string("PLAN ") + user + (pkg_fd >= 0
		? "\nJOB install kanso-system\nFILES 1\n"
		: "\nJOB remove kanso-system\nFILES 0\n");
	if (Ask(request.c_str(), fds, &text, out) != 0)
		return -1;
	return HelperApplyReply(text, out);
}

int
HelperSystemGoBack(const char *user, const char *pass, HelperResult *out)
{
	if (out == nullptr)
		return -1;
	if (!HelperAccepts(user, pass, nullptr)) {
		out->line = "The name or password is not valid";
		return -1;
	}
	char request[512];
	int n = snprintf(request, sizeof(request),
		"APPLY %s\nPASS %s\nJOB remove kanso-system\nFILES 0\n", user, pass);
	int rc = -1;
	std::string text;
	if (n > 0 && (size_t)n < sizeof(request))
		rc = Ask(request, std::vector<int>(), &text, out);
	explicit_bzero(request, sizeof(request));
	return rc != 0 ? -1 : HelperApplyReply(text, out);
}

int
HelperRemove(const char *user, const char *pass, const char *name,
	HelperResult *out)
{
	if (user == nullptr || pass == nullptr || name == nullptr)
		return -1;
	if (!HelperAccepts(user, pass, name)) {
		if (out != nullptr)
			out->line = "The name or password is not valid";
		return -1;
	}
	char request[512];
	int n = snprintf(request, sizeof(request), "REMOVE %s %s\nPASS %s\n",
		user, name, pass);
	int rc = -1;
	if (n > 0 && (size_t)n < sizeof(request))
		rc = Exchange(request, -1, false, out);
	explicit_bzero(request, sizeof(request));
	return rc;
}
