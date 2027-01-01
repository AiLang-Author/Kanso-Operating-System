/*
 * System-scope activation on a running machine.
 * Listens on the abstract socket \0kanso/kpac. Not an Init unit.
 * Not the kanso/install socket. INSTALL carries the package as an
 * open file descriptor. The helper does not open a caller path.
 * A missing or unusable
 * /usr/share/kanso/keys/kanso-packages-2026.pub is status 11, the same
 * as a package that does not verify. KPAC_TEST_UNSIGNED is the only
 * build that skips the check, and the image build does not set it.
 */

#include "activate_req.h"
#include "kpac_fetch.h"

#include "kpac.h"
#include "kpac_vfs.h"

#include <libpq-fe.h>

#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static const char kSockName[] = "kanso/kpac";
static const char kLogDir[] = "/var/log/kanso";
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

// The helper writes PG directly, so FileTree's change counter does not
// move on its own and clients keep stale answers (the Deskbar menu).
// CHANGED makes PID 1 bump it. Best effort: the commit already stands.
static void
notify_filetree(void)
{
	static const char kFileTree[] = "kanso/filetree";
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return;
	timeval wait = {2, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof(wait));
	sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path + 1, kFileTree, sizeof(kFileTree) - 1);
	socklen_t length = (socklen_t)(offsetof(sockaddr_un, sun_path)
		+ sizeof(kFileTree));
	if (connect(fd, reinterpret_cast<sockaddr *>(&address), length) == 0
		&& write_all(fd, "CHANGED\n", 8) == 0) {
		char ack[16];
		while (read(fd, ack, sizeof(ack)) > 0) {
		}
	}
	close(fd);
}

static void
send_status(int fd, int status)
{
	char buf[128];
	int n = kpac_reply_text(buf, sizeof(buf), status);
	if (n > 0)
		write_all(fd, buf, (size_t)n);
}

static void
copy_field(char *dst, size_t cap, const char *src)
{
	size_t j = 0;
	if (src == nullptr)
		src = "";
	for (size_t i = 0; src[i] != '\0' && j + 1 < cap; i++) {
		unsigned char c = (unsigned char)src[i];
		if (c == '\t' || c == '\n' || c == '\r')
			c = ' ';
		dst[j++] = (char)c;
	}
	dst[j] = '\0';
}

static int
send_installed(int fd, PGconn *db)
{
	PGresult *rows = PQexec(db,
		"SELECT name, COALESCE(version, ''), COALESCE(trust, ''), "
		"COALESCE(installed_by, ''), COALESCE(category, 'app') FROM packages "
		"WHERE installed = true ORDER BY name");
	if (rows == nullptr || PQresultStatus(rows) != PGRES_TUPLES_OK) {
		if (rows != nullptr)
			PQclear(rows);
		return -1;
	}
	int n = PQntuples(rows);
	for (int i = 0; i < n; i++) {
		char name[129];
		char version[65];
		char trust[33];
		char by[65];
		char category[33];
		copy_field(name, sizeof(name), PQgetvalue(rows, i, 0));
		copy_field(version, sizeof(version), PQgetvalue(rows, i, 1));
		copy_field(trust, sizeof(trust), PQgetvalue(rows, i, 2));
		copy_field(by, sizeof(by), PQgetvalue(rows, i, 3));
		copy_field(category, sizeof(category), PQgetvalue(rows, i, 4));
		char line[400];
		int wrote = snprintf(line, sizeof(line), "%s\t%s\t%s\t%s\t%s\n",
			name, version, trust, by, category);
		if (wrote > 0 && (size_t)wrote < sizeof(line))
			write_all(fd, line, (size_t)wrote);
	}
	PQclear(rows);
	const char trailer[] = "\x1eSTATUS 0\n";
	return write_all(fd, trailer, sizeof(trailer) - 1);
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
	/* The image ships no /var/log/kanso; the first log line makes it. */
	if (mkdir(kLogDir, 0750) != 0 && errno != EEXIST)
		return;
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
close_fds(int *fds, int n)
{
	if (fds == nullptr)
		return;
	for (int i = 0; i < n; i++) {
		if (fds[i] >= 0) {
			close(fds[i]);
			fds[i] = -1;
		}
	}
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
	int pkg_fds[KPAC_HELPER_MAX_FILES];
	for (int i = 0; i < KPAC_HELPER_MAX_FILES; i++)
		pkg_fds[i] = -1;
	int fd_count = 0;
	int recvd = kpac_req_recv(conn, req, sizeof(req), &req_n, pkg_fds,
		KPAC_HELPER_MAX_FILES, &fd_count);
	if (recvd != 0) {
		wipe(req, sizeof(req));
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		send_status(conn, recvd < 0 ? 8 : recvd);
		return;
	}
	int op = KPAC_OP_NONE;
	int job = 0;
	int file_count = -1;
	char user[33];
	char name[4096];
	const char *pass = nullptr;
	size_t pass_len = 0;
	if (kpac_req_parse(req, req_n, &op, user, sizeof(user), name,
			sizeof(name), &pass, &pass_len, &job, &file_count) != 0) {
		wipe(req, sizeof(req));
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		send_status(conn, 8);
		return;
	}
	char password[129];
	explicit_bzero(password, sizeof(password));
	if (op != KPAC_OP_LIST && op != KPAC_OP_PLAN) {
		if (pass == nullptr || pass_len >= sizeof(password)) {
			wipe(req, sizeof(req));
			close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
			send_status(conn, 8);
			return;
		}
		memcpy(password, pass, pass_len);
		password[pass_len] = '\0';
	}
	wipe(req, sizeof(req));

	int fd_status = kpac_req_fd_status(op, fd_count);
	if (fd_status != 0) {
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		wipe(password, sizeof(password));
		send_status(conn, fd_status);
		return;
	}

	char info[512];
	conninfo(info, sizeof(info));
	PGconn *db = PQconnectdb(info);
	if (PQstatus(db) != CONNECTION_OK) {
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		wipe(password, sizeof(password));
		PQfinish(db);
		send_status(conn, 2);
		return;
	}
	static int synced = 0;
	if (!synced && kpac_system_sync(db) == 0)
		synced = 1;
	static int seeded = 0;
	if (!seeded && kpac_seed_image_apps(db) == KPAC_OK)
		seeded = 1;
	if (op == KPAC_OP_LIST) {
		int listed = send_installed(conn, db);
		PQfinish(db);
		if (listed != 0)
			send_status(conn, 2);
		return;
	}
	if (op == KPAC_OP_PLAN || op == KPAC_OP_APPLY) {
		if (kpac_req_apply_fds(file_count, fd_count) != 0) {
			close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
			wipe(password, sizeof(password));
			PQfinish(db);
			send_status(conn, 8);
			return;
		}
		if (op == KPAC_OP_APPLY) {
			int auth = kpac_helper_auth(db, user, password);
			wipe(password, sizeof(password));
			if (auth != 0) {
				close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
				PQfinish(db);
				send_status(conn, auth < 0 ? 2 : auth);
				return;
			}
		} else
			wipe(password, sizeof(password));
		int have_key = -1;
		uint8_t key[32];
		explicit_bzero(key, sizeof(key));
		int key_status = kpac_helper_key_status();
		if (key_status == 1) {
			if (kpac_helper_copy_key(key))
				have_key = 1;
		} else if (key_status == 0) {
#ifdef KPAC_TEST_UNSIGNED
			have_key = 0;
#else
			have_key = -1;
#endif
		}
		char reply[8192];
		reply[0] = '\0';
		int applied = kpac_helper_apply(db, op == KPAC_OP_PLAN, job, name,
			pkg_fds, fd_count, key, have_key, reply, sizeof(reply));
		wipe(key, sizeof(key));
		PQfinish(db);
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		if (op == KPAC_OP_APPLY)
			notify_filetree();
		if (applied != 0 || reply[0] == '\0')
			send_status(conn, 2);
		else
			write_all(conn, reply, strlen(reply));
		return;
	}

	int auth = kpac_helper_auth(db, user, password);
	wipe(password, sizeof(password));
	if (auth != 0) {
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		PQfinish(db);
		send_status(conn, auth < 0 ? 2 : auth);
		return;
	}
	if (op == KPAC_OP_REMOVE) {
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		kpac_status st = kpac_deactivate(db, name, nullptr);
		PQfinish(db);
		notify_filetree();
		send_status(conn, st == KPAC_OK ? 0 : (int)st);
		return;
	}

	int pkg_fd = pkg_fds[0];
	struct stat stbuf;
	if (pkg_fd < 0 || fstat(pkg_fd, &stbuf) != 0 || !S_ISREG(stbuf.st_mode)) {
		close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
		PQfinish(db);
		send_status(conn, 10);
		return;
	}
	kpac *pkg = nullptr;
	kpac_status opened = kpac_open_fd(pkg_fd, &pkg);
	close_fds(pkg_fds, KPAC_HELPER_MAX_FILES);
	if (opened != KPAC_OK) {
		PQfinish(db);
		send_status(conn, (int)opened);
		return;
	}

	int key_status = kpac_helper_key_status();
	const char *trust_override = nullptr;
	int gate = 0;
	if (key_status == 1) {
		uint8_t key[32];
		if (!kpac_helper_copy_key(key))
			gate = 11;
		else {
			gate = kpac_helper_signature_status(pkg, key);
			wipe(key, sizeof(key));
			if (gate == 0)
				trust_override = "verified";
		}
	} else if (key_status == 0) {
#ifdef KPAC_TEST_UNSIGNED
		gate = 0;
#else
		gate = 11;
#endif
	} else
		gate = 11;
	if (gate != 0) {
		kpac_close(pkg);
		PQfinish(db);
		send_status(conn, gate);
		return;
	}
	int base_status = kpac_helper_requires_status(pkg);
	if (base_status != 0) {
		kpac_close(pkg);
		PQfinish(db);
		send_status(conn, base_status);
		return;
	}

	kpac_status fetched = kpac_fetch_prepare(pkg);
	if (fetched != KPAC_OK) {
		kpac_close(pkg);
		PQfinish(db);
		send_status(conn, (int)fetched);
		return;
	}
	kpac_activate_opts opt;
	opt.scope = "system";
	opt.blob_dir = "/data/blobs";
	opt.kpac_path = nullptr;
	opt.core_update = 0;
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
	notify_filetree();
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
	signal(SIGPIPE, SIG_IGN);
	if (kpac_system_recover() != 0)
		fprintf(stderr, "kpac-activate: a cut-short system update could not "
			"be put right\n");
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
		// A request holds the whole package and its decoded members.
		// glibc keeps freed heap pages in the process, so this long-lived
		// helper would stay at its largest install. Hand them back.
		malloc_trim(0);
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
