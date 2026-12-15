/*
 * System-scope activation on a running machine.
 * Listens on the abstract socket \0kanso/kpac. Not an Init unit.
 * Not the kanso/install socket. The accepted public key is unnamed,
 * so this process is not offered on the real PC and it does not
 * return status 11.
 */

#include "activate_req.h"

#include "kpac.h"
#include "kpac_vfs.h"

#include <libpq-fe.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static const char kSockName[] = "kanso/kpac";
static const char kLogPath[] = "/var/log/kanso/kpac.log";

static void
wipe(void *p, size_t n)
{
	if (p != nullptr && n > 0)
		explicit_bzero(p, n);
}

static int
write_all(int fd, const char *p, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, p + off, n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (w == 0)
			return -1;
		off += (size_t)w;
	}
	return 0;
}

static void
send_status(int fd, int status)
{
	char buf[128];
	int n = kpac_reply_text(buf, sizeof(buf), status);
	if (n > 0)
		write_all(fd, buf, (size_t)n);
}

static int
read_request(int fd, char *buf, size_t cap, size_t *out_n)
{
	size_t n = 0;
	int lines = 0;
	while (n + 1 < cap && lines < 2) {
		char c;
		ssize_t got = recv(fd, &c, 1, 0);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (got == 0)
			break;
		buf[n++] = c;
		if (c == '\n')
			lines++;
	}
	if (lines == 2 && n < cap) {
		char c;
		ssize_t got = recv(fd, &c, 1, MSG_DONTWAIT);
		if (got < 0 && errno == EINTR)
			got = recv(fd, &c, 1, MSG_DONTWAIT);
		if (got == 1)
			buf[n++] = c;
	}
	*out_n = n;
	return 0;
}

static void
conninfo(char *dst, size_t n)
{
	const char *host = getenv("KANSO_PG_HOST");
	const char *port = getenv("KANSO_PG_PORT");
	const char *db = getenv("KANSO_PG_DB");
	const char *user = getenv("KANSO_PG_SUPER");
	if (host == nullptr || host[0] == '\0')
		host = "/run/postgresql";
	if (port == nullptr || port[0] == '\0')
		port = "5432";
	if (db == nullptr || db[0] == '\0')
		db = "kanso";
	if (user == nullptr || user[0] == '\0')
		user = "postgres";
	snprintf(dst, n, "host=%s port=%s dbname=%s user=%s", host, port, db,
		user);
}

static void
append_log(const char *line)
{
	int fd = open(kLogPath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
	if (fd < 0)
		return;
	size_t n = strlen(line);
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, line + off, n - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (w == 0)
			break;
		off += (size_t)w;
	}
	close(fd);
}

static const char *
library_trust(const kpac *pkg)
{
	return kpac_signature_present(pkg) ? "present" : "unsigned";
}

static void
serve(int conn)
{
	struct ucred cred;
	socklen_t cred_len = sizeof(cred);
	if (getsockopt(conn, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) != 0
		|| kpac_peer_status(cred.uid) != 0) {
		send_status(conn, 7);
		return;
	}

	char req[8192];
	size_t req_n = 0;
	if (read_request(conn, req, sizeof(req), &req_n) != 0) {
		wipe(req, sizeof(req));
		send_status(conn, 8);
		return;
	}
	char user[33];
	char path[4096];
	const char *pass = nullptr;
	size_t pass_len = 0;
	if (kpac_req_parse(req, req_n, user, sizeof(user), path, sizeof(path),
			&pass, &pass_len) != 0) {
		wipe(req, sizeof(req));
		send_status(conn, 8);
		return;
	}
	char password[129];
	if (pass_len >= sizeof(password)) {
		wipe(req, sizeof(req));
		send_status(conn, 8);
		return;
	}
	memcpy(password, pass, pass_len);
	password[pass_len] = '\0';
	wipe(req, sizeof(req));

	char info[512];
	conninfo(info, sizeof(info));
	PGconn *db = PQconnectdb(info);
	if (PQstatus(db) != CONNECTION_OK) {
		wipe(password, sizeof(password));
		PQfinish(db);
		send_status(conn, 2);
		return;
	}
	int auth = kpac_helper_auth(db, user, password);
	wipe(password, sizeof(password));
	if (auth != 0) {
		PQfinish(db);
		send_status(conn, auth < 0 ? 2 : auth);
		return;
	}
	if (kpac_helper_file_status(path) != 0) {
		PQfinish(db);
		send_status(conn, 10);
		return;
	}

	kpac *pkg = nullptr;
	kpac_status opened = kpac_open(path, &pkg);
	if (opened != KPAC_OK) {
		PQfinish(db);
		send_status(conn, (int)opened);
		return;
	}

	/* The accepted public key is unnamed, so have_key is 0 and this
	   does not call kpac_signature_verify. Status 11 stays unreachable.
	   A named key would verify [0, signature_offset) and pass that
	   result as verify_rc. */
	const char *trust_override = nullptr;
	int gate = kpac_sig_gate(kpac_helper_have_key(),
		kpac_signature_present(pkg), 0, &trust_override);
	if (gate != 0) {
		kpac_close(pkg);
		PQfinish(db);
		send_status(conn, gate);
		return;
	}

	kpac_activate_opts opt;
	opt.scope = "system";
	opt.blob_dir = "/data/blobs";
	opt.kpac_path = path;
	kpac_status st = kpac_activate(db, pkg, &opt);
	const char *trust = library_trust(pkg);
	int committed = st == KPAC_OK;
	const kpac_identity *id = kpac_get_identity(pkg);
	if (committed && trust_override != nullptr && id != nullptr
		&& kpac_helper_mark_verified(db, id->name) == 0)
		trust = trust_override;
	char line[512];
	if (id != nullptr && kpac_log_line(line, sizeof(line), time(nullptr),
			user, id->name, id->version, trust, committed) == 0)
		append_log(line);
	kpac_close(pkg);
	PQfinish(db);
	if (st == KPAC_OK)
		send_status(conn, 0);
	else
		send_status(conn, (int)st);
}

static int
helper_main(void)
{
	if (geteuid() != 0) {
		fprintf(stderr, "kpac-activate: the helper has to run as root\n");
		return 1;
	}
	if (kpac_helper_have_key() == 0) {
		fprintf(stderr,
			"kpac-activate: public key is not named; not for the real PC\n");
	}
	signal(SIGPIPE, SIG_IGN);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return 1;
	sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path + 1, kSockName, sizeof(kSockName) - 1);
	socklen_t length = (socklen_t)(offsetof(sockaddr_un, sun_path)
		+ sizeof(kSockName));
	if (bind(fd, reinterpret_cast<sockaddr *>(&address), length) != 0)
		return errno == EADDRINUSE ? 0 : 1;
	if (listen(fd, 1) != 0)
		return 1;
	for (;;) {
		int conn = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
		if (conn < 0) {
			if (errno == EINTR)
				continue;
			return 1;
		}
		serve(conn);
		close(conn);
	}
}

int
main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--helper") == 0)
		return helper_main();
	fprintf(stderr, "kpac-activate: usage: kpac-activate --helper\n");
	return 1;
}
