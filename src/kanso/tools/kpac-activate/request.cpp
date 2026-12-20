#include "activate_req.h"

#include <libpq-fe.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/stat.h>

static const char kImageKey[] =
	"/usr/share/kanso/keys/kanso-packages-2026.pub";

static int g_key_status = -1;
static uint8_t g_key[32];
static const char kPackageKeyId[] = "kanso-packages-2026";

int
kpac_helper_read_key(const char *path, uint8_t out[32])
{
	if (path == nullptr || out == nullptr)
		return 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return 0;
	uint8_t buf[33];
	size_t n = 0;
	while (n < sizeof(buf)) {
		ssize_t got = read(fd, buf + n, sizeof(buf) - n);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			explicit_bzero(buf, sizeof(buf));
			return 0;
		}
		if (got == 0)
			break;
		n += (size_t)got;
	}
	close(fd);
	int ok = n == 32;
	if (ok)
		memcpy(out, buf, 32);
	explicit_bzero(buf, sizeof(buf));
	return ok;
}

int
kpac_helper_key_file(const char *path, uint8_t out[32])
{
	if (path == nullptr)
		return 11;
	struct stat st;
	if (lstat(path, &st) != 0) {
#ifdef KPAC_TEST_UNSIGNED
		if (errno == ENOENT)
			return 0;
#endif
		return 11;
	}
	if (!S_ISREG(st.st_mode) || st.st_size != 32 || out == nullptr)
		return 11;
	if (!kpac_helper_read_key(path, out))
		return 11;
	return 1;
}

int
kpac_helper_key_status(void)
{
	if (g_key_status >= 0)
		return g_key_status;
	g_key_status = kpac_helper_key_file(kImageKey, g_key);
	if (g_key_status != 1)
		explicit_bzero(g_key, sizeof(g_key));
	return g_key_status;
}

int
kpac_helper_have_key(void)
{
	return kpac_helper_key_status() == 1;
}

int
kpac_helper_signature_status(const kpac *pkg, const uint8_t key[32])
{
	if (pkg == nullptr || key == nullptr)
		return 11;
	const uint8_t *id = nullptr;
	size_t id_len = 0;
	if (kpac_signature_key_id(pkg, &id, &id_len) != 1)
		return 11;
	if (id_len != sizeof(kPackageKeyId) - 1
		|| memcmp(id, kPackageKeyId, id_len) != 0)
		return 11;
	if (kpac_signature_verify(pkg, key) != 1)
		return 11;
	return 0;
}

int
kpac_helper_copy_key(uint8_t out[32])
{
	if (out == nullptr || !kpac_helper_have_key())
		return 0;
	memcpy(out, g_key, 32);
	return 1;
}

static int
user_char(unsigned char c)
{
	if (c >= 'A' && c <= 'Z')
		return 1;
	if (c >= 'a' && c <= 'z')
		return 1;
	if (c >= '0' && c <= '9')
		return 1;
	return c == '_';
}

static int
name_char(unsigned char c, int first)
{
	if (c >= 'A' && c <= 'Z')
		return 1;
	if (c >= 'a' && c <= 'z')
		return 1;
	if (c >= '0' && c <= '9')
		return 1;
	if (first)
		return 0;
	return c == '_' || c == '.' || c == ':' || c == '/' || c == '+'
		|| c == '-';
}

static int
package_name_ok(const char *s, size_t n)
{
	if (n < 1 || n > 128 || !name_char((unsigned char)s[0], 1))
		return 0;
	for (size_t i = 1; i < n; i++) {
		if (!name_char((unsigned char)s[i], 0))
			return 0;
	}
	return 1;
}

static int
find_nl(const char *buf, size_t n, size_t from, const char **nl)
{
	for (size_t i = from; i < n; i++) {
		if (buf[i] == '\n') {
			*nl = buf + i;
			return 0;
		}
	}
	return -1;
}

static int
parse_pass(const char *line, const char *nl, const char **pass,
	size_t *pass_len)
{
	static const char kPass[] = "PASS ";
	size_t line_n = (size_t)(nl - line);
	if (line_n < sizeof(kPass) - 1
		|| memcmp(line, kPass, sizeof(kPass) - 1) != 0)
		return 8;
	const char *pw = line + (sizeof(kPass) - 1);
	size_t pw_n = (size_t)(nl - pw);
	if (pw_n < 1 || pw_n > 128)
		return 8;
	*pass = pw;
	*pass_len = pw_n;
	return 0;
}

static int
copy_user(const char *s, size_t n, char *user, size_t user_cap)
{
	if (n < 1 || n > 32 || n >= user_cap)
		return 8;
	for (size_t i = 0; i < n; i++) {
		if (!user_char((unsigned char)s[i]))
			return 8;
	}
	memcpy(user, s, n);
	user[n] = '\0';
	return 0;
}

/* One name, or several separated by a single space. "*" is update only. */
static int
job_names_ok(int op, const char *nm, size_t nn)
{
	if (nn == 1 && nm[0] == '*')
		return op == KPAC_REQ_JOB_UPDATE;
	size_t i = 0;
	int count = 0;
	while (i < nn) {
		if (nm[i] == ' ')
			return 0;
		size_t start = i;
		while (i < nn && nm[i] != ' ')
			i++;
		if (!package_name_ok(nm + start, i - start))
			return 0;
		count++;
		if (count > 64)
			return 0;
		if (i == nn)
			break;
		i++;
		if (i == nn)
			return 0;
	}
	if (count < 1)
		return 0;
	if (op == KPAC_REQ_JOB_UPDATE && count != 1)
		return 0;
	return 1;
}

static int
parse_job_line(const char *s, size_t n, int *job, char *name, size_t name_cap)
{
	if (n < 5 || memcmp(s, "JOB ", 4) != 0)
		return 8;
	const char *rest = s + 4;
	size_t rn = n - 4;
	int op = 0;
	const char *nm = nullptr;
	size_t nn = 0;
	if (rn >= 8 && memcmp(rest, "install ", 8) == 0) {
		op = KPAC_REQ_JOB_INSTALL;
		nm = rest + 8;
		nn = rn - 8;
	} else if (rn >= 7 && memcmp(rest, "remove ", 7) == 0) {
		op = KPAC_REQ_JOB_REMOVE;
		nm = rest + 7;
		nn = rn - 7;
	} else if (rn >= 7 && memcmp(rest, "update ", 7) == 0) {
		op = KPAC_REQ_JOB_UPDATE;
		nm = rest + 7;
		nn = rn - 7;
	} else
		return 8;
	if (!job_names_ok(op, nm, nn))
		return 8;
	if (nn >= name_cap)
		return 8;
	memcpy(name, nm, nn);
	name[nn] = '\0';
	*job = op;
	return 0;
}

static int
parse_files_line(const char *s, size_t n, int *file_count)
{
	if (n < 7 || memcmp(s, "FILES ", 6) != 0)
		return 8;
	const char *num = s + 6;
	size_t nn = n - 6;
	if (nn < 1)
		return 8;
	int v = 0;
	for (size_t i = 0; i < nn; i++) {
		if (num[i] < '0' || num[i] > '9')
			return 8;
		v = v * 10 + (num[i] - '0');
		if (v > KPAC_HELPER_MAX_FILES)
			return 8;
	}
	*file_count = v;
	return 0;
}

/* ends[i] is the index of newline i. Exactly want lines, no trailer. */
static int
split_exact(const char *buf, size_t n, int want, size_t *ends)
{
	size_t from = 0;
	for (int i = 0; i < want; i++) {
		const char *nl = nullptr;
		if (find_nl(buf, n, from, &nl) != 0)
			return -1;
		ends[i] = (size_t)(nl - buf);
		from = ends[i] + 1;
	}
	if (from != n)
		return -1;
	return 0;
}

static int
parse_plan(const char *buf, size_t n, int *op, char *user, size_t user_cap,
	char *name, size_t name_cap, int *job, int *file_count)
{
	size_t ends[3];
	if (split_exact(buf, n, 3, ends) != 0)
		return 8;
	size_t l0 = ends[0];
	if (l0 < 5 || memcmp(buf, "PLAN ", 5) != 0)
		return 8;
	if (copy_user(buf + 5, l0 - 5, user, user_cap) != 0)
		return 8;
	if (parse_job_line(buf + ends[0] + 1, ends[1] - ends[0] - 1, job, name,
			name_cap) != 0)
		return 8;
	if (parse_files_line(buf + ends[1] + 1, ends[2] - ends[1] - 1,
			file_count) != 0)
		return 8;
	*op = KPAC_OP_PLAN;
	return 0;
}

static int
parse_apply(const char *buf, size_t n, int *op, char *user, size_t user_cap,
	char *name, size_t name_cap, const char **pass, size_t *pass_len,
	int *job, int *file_count)
{
	size_t ends[4];
	if (split_exact(buf, n, 4, ends) != 0)
		return 8;
	size_t l0 = ends[0];
	if (l0 < 6 || memcmp(buf, "APPLY ", 6) != 0)
		return 8;
	if (copy_user(buf + 6, l0 - 6, user, user_cap) != 0)
		return 8;
	if (parse_pass(buf + ends[0] + 1, buf + ends[1], pass, pass_len) != 0)
		return 8;
	if (parse_job_line(buf + ends[1] + 1, ends[2] - ends[1] - 1, job, name,
			name_cap) != 0)
		return 8;
	if (parse_files_line(buf + ends[2] + 1, ends[3] - ends[2] - 1,
			file_count) != 0)
		return 8;
	*op = KPAC_OP_APPLY;
	return 0;
}

int
kpac_req_parse(const char *buf, size_t n, int *op,
	char *user, size_t user_cap,
	char *name, size_t name_cap,
	const char **pass, size_t *pass_len,
	int *job, int *file_count)
{
	if (buf == nullptr || op == nullptr || user == nullptr
		|| name == nullptr || pass == nullptr || pass_len == nullptr
		|| job == nullptr || file_count == nullptr)
		return 8;
	for (size_t i = 0; i < n; i++) {
		if (buf[i] == '\0')
			return 8;
	}
	if (user_cap < 33 || name_cap < 129)
		return 8;
	*op = KPAC_OP_NONE;
	*pass = nullptr;
	*pass_len = 0;
	*job = 0;
	*file_count = -1;
	user[0] = '\0';
	name[0] = '\0';

	const char *nl1 = nullptr;
	if (find_nl(buf, n, 0, &nl1) != 0)
		return 8;
	if ((size_t)(nl1 - buf) == 4 && memcmp(buf, "LIST", 4) == 0) {
		if ((size_t)(nl1 + 1 - buf) != n)
			return 8;
		*op = KPAC_OP_LIST;
		return 0;
	}
	size_t l1 = (size_t)(nl1 - buf);
	if (l1 >= 5 && memcmp(buf, "PLAN ", 5) == 0)
		return parse_plan(buf, n, op, user, user_cap, name, name_cap, job,
			file_count);
	if (l1 >= 6 && memcmp(buf, "APPLY ", 6) == 0)
		return parse_apply(buf, n, op, user, user_cap, name, name_cap, pass,
			pass_len, job, file_count);

	const char *nl2 = nullptr;
	if (find_nl(buf, n, (size_t)(nl1 + 1 - buf), &nl2) != 0)
		return 8;
	if ((size_t)(nl2 + 1 - buf) != n)
		return 8;

	int kind = 0;
	const char *rest = nullptr;
	if (l1 >= 8 && memcmp(buf, "INSTALL ", 8) == 0) {
		kind = KPAC_OP_INSTALL;
		rest = buf + 8;
	} else if (l1 >= 7 && memcmp(buf, "REMOVE ", 7) == 0) {
		kind = KPAC_OP_REMOVE;
		rest = buf + 7;
	} else
		return 8;

	size_t ulen = 0;
	while (rest + ulen < nl1 && user_char((unsigned char)rest[ulen]))
		ulen++;
	if (ulen < 1 || ulen > 32)
		return 8;
	if (kind == KPAC_OP_INSTALL) {
		if (rest + ulen != nl1)
			return 8;
	} else {
		if (rest + ulen >= nl1 || rest[ulen] != ' ')
			return 8;
		const char *nb = rest + ulen + 1;
		size_t nlen = (size_t)(nl1 - nb);
		if (!package_name_ok(nb, nlen) || nlen >= name_cap)
			return 8;
		memcpy(name, nb, nlen);
		name[nlen] = '\0';
	}
	memcpy(user, rest, ulen);
	user[ulen] = '\0';
	if (parse_pass(nl1 + 1, nl2, pass, pass_len) != 0)
		return 8;
	*op = kind;
	return 0;
}

int
kpac_helper_requires_status(const kpac *pkg)
{
	if (pkg == nullptr)
		return 12;
	uint32_t n = kpac_resolvable_count(pkg);
	int saw_base = 0;
	for (uint32_t i = 0; i < n; i++) {
		kpac_resolvable row;
		if (kpac_resolvable_at(pkg, i, &row) != KPAC_OK)
			return 12;
		if (row.kind != 2)
			continue;
		if (row.name == nullptr || strcmp(row.name, "kanso_base") != 0)
			return 12;
		saw_base = 1;
	}
	return saw_base ? 0 : 12;
}

int
kpac_req_fd_status(int op, int fd_count)
{
	if (op == KPAC_OP_PLAN || op == KPAC_OP_APPLY)
		return 0;
	if (op == KPAC_OP_INSTALL) {
		if (fd_count == 0)
			return 10;
		if (fd_count != 1)
			return 8;
		return 0;
	}
	if (fd_count != 0)
		return 8;
	return 0;
}

int
kpac_req_apply_fds(int declared, int got)
{
	if (declared < 0 || declared > KPAC_HELPER_MAX_FILES || declared != got)
		return 8;
	return 0;
}

static int
request_ready(const char *buf, size_t n)
{
	size_t lines = 0;
	size_t first_nl = 0;
	for (size_t i = 0; i < n; i++) {
		if (buf[i] != '\n')
			continue;
		if (lines == 0)
			first_nl = i;
		lines++;
	}
	if (lines == 0)
		return 0;
	if (first_nl == 4 && memcmp(buf, "LIST", 4) == 0)
		return 1;
	if (first_nl >= 5 && memcmp(buf, "PLAN ", 5) == 0)
		return lines >= 3;
	if (first_nl >= 6 && memcmp(buf, "APPLY ", 6) == 0)
		return lines >= 4;
	return lines >= 2;
}

static void
close_stored(int *pkg_fds, int pkg_cap)
{
	if (pkg_fds == nullptr)
		return;
	for (int i = 0; i < pkg_cap; i++) {
		if (pkg_fds[i] >= 0) {
			close(pkg_fds[i]);
			pkg_fds[i] = -1;
		}
	}
}

/* Stores fds up to pkg_cap and closes the rest. *fd_count counts every
   fd, including the ones that were closed. -1 when the control message
   was truncated. */
static int
collect_fds(struct msghdr *msg, int *pkg_fds, int pkg_cap, int *fd_count)
{
	int trunc = (msg->msg_flags & MSG_CTRUNC) != 0;
	for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(msg); cmsg != nullptr;
		cmsg = CMSG_NXTHDR(msg, cmsg)) {
		if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
			continue;
		if (cmsg->cmsg_len < CMSG_LEN(0))
			continue;
		size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
		size_t nfd = bytes / sizeof(int);
		int *fds = reinterpret_cast<int *>(CMSG_DATA(cmsg));
		for (size_t i = 0; i < nfd; i++) {
			if (pkg_fds != nullptr && *fd_count < pkg_cap)
				pkg_fds[*fd_count] = fds[i];
			else
				close(fds[i]);
			(*fd_count)++;
		}
	}
	return trunc ? -1 : 0;
}

int
kpac_req_recv(int fd, char *buf, size_t cap, size_t *out_n,
	int *pkg_fds, int pkg_cap, int *fd_count)
{
	if (buf == nullptr || out_n == nullptr || pkg_fds == nullptr
		|| fd_count == nullptr || cap < 2 || pkg_cap < 1)
		return -1;
	*out_n = 0;
	*fd_count = 0;
	for (int i = 0; i < pkg_cap; i++)
		pkg_fds[i] = -1;
	while (*out_n + 1 < cap && !request_ready(buf, *out_n)) {
		struct iovec iov;
		iov.iov_base = buf + *out_n;
		iov.iov_len = cap - 1 - *out_n;
		union {
			char raw[CMSG_SPACE(sizeof(int) * KPAC_HELPER_MAX_FILES)];
			struct cmsghdr align;
		} control;
		memset(&control, 0, sizeof(control));
		struct msghdr msg;
		memset(&msg, 0, sizeof(msg));
		msg.msg_iov = &iov;
		msg.msg_iovlen = 1;
		msg.msg_control = control.raw;
		msg.msg_controllen = sizeof(control.raw);
		ssize_t got = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			close_stored(pkg_fds, pkg_cap);
			return -1;
		}
		if (got == 0)
			break;
		if (collect_fds(&msg, pkg_fds, pkg_cap, fd_count) != 0
			|| *fd_count > KPAC_HELPER_MAX_FILES) {
			close_stored(pkg_fds, pkg_cap);
			return 8;
		}
		*out_n += (size_t)got;
	}

	char extra;
	struct iovec iov;
	iov.iov_base = &extra;
	iov.iov_len = 1;
	union {
		char raw[CMSG_SPACE(sizeof(int) * KPAC_HELPER_MAX_FILES)];
		struct cmsghdr align;
	} control;
	memset(&control, 0, sizeof(control));
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control.raw;
	msg.msg_controllen = sizeof(control.raw);
	ssize_t got = recvmsg(fd, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	if (got < 0 && errno == EINTR)
		got = recvmsg(fd, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return 0;
	if (got == 0)
		return 0;
	int extra_fds[KPAC_HELPER_MAX_FILES];
	for (int i = 0; i < KPAC_HELPER_MAX_FILES; i++)
		extra_fds[i] = -1;
	int extra_count = 0;
	int harvested = 0;
	if (got > 0)
		harvested = collect_fds(&msg, extra_fds, KPAC_HELPER_MAX_FILES,
			&extra_count);
	close_stored(extra_fds, KPAC_HELPER_MAX_FILES);
	if (got > 0 || extra_count > 0 || harvested != 0) {
		close_stored(pkg_fds, pkg_cap);
		return 8;
	}
	close_stored(pkg_fds, pkg_cap);
	return -1;
}

int
kpac_peer_status(uid_t uid)
{
	if (uid != 0 && uid < 1000)
		return 7;
	return 0;
}

int
kpac_helper_file_status(const char *path)
{
	if (path == nullptr || path[0] != '/')
		return 10;
	struct stat st;
	if (lstat(path, &st) != 0)
		return 10;
	if (!S_ISREG(st.st_mode))
		return 10;
	return 0;
}

int
kpac_sig_gate(int have_key, int present, int verify_rc, const char **trust)
{
	if (trust != nullptr)
		*trust = nullptr;
	if (!have_key)
		return 0;
	if (!present || verify_rc != 1)
		return 11;
	if (trust != nullptr)
		*trust = "verified";
	return 0;
}

static const char *
reply_line(int status)
{
	if (status == 0)
		return "kpac-activate: ok";
	if (status == 7)
		return "kpac-activate: refused";
	if (status == 8)
		return "kpac-activate: bad request";
	if (status == 9)
		return "kpac-activate: auth failed";
	if (status == 10)
		return "kpac-activate: no file";
	if (status == 11)
		return "kpac-activate: signature required";
	if (status == 12)
		return "kpac-activate: requires only kanso_base";
	if (status >= 1 && status <= 6)
		return "kpac-activate: activate failed";
	return "kpac-activate: bad request";
}

int
kpac_reply_text(char *dst, size_t cap, int status)
{
	if (dst == nullptr || cap == 0)
		return -1;
	int n = snprintf(dst, cap, "%s\n\x1eSTATUS %d\n", reply_line(status),
		status);
	if (n < 0 || (size_t)n >= cap)
		return -1;
	return n;
}

int
kpac_helper_auth(PGconn *conn, const char *user, const char *pass)
{
	if (conn == nullptr || user == nullptr || pass == nullptr)
		return -1;
	const char *vals[2] = { user, pass };
	PGresult *r = PQexecParams(conn,
		"SELECT 1 FROM users "
		"WHERE username = $1 "
		"  AND is_admin = true "
		"  AND password_hash = crypt($2, password_hash)",
		2, nullptr, vals, nullptr, nullptr, 0);
	if (r == nullptr || PQresultStatus(r) != PGRES_TUPLES_OK) {
		if (r != nullptr)
			PQclear(r);
		return -1;
	}
	int rows = PQntuples(r);
	PQclear(r);
	return rows > 0 ? 0 : 9;
}

int
kpac_helper_mark_verified(PGconn *conn, const char *name)
{
	if (conn == nullptr || name == nullptr || name[0] == '\0')
		return -1;
	const char *vals[1] = { name };
	PGresult *r = PQexecParams(conn,
		"UPDATE packages SET trust='verified' WHERE name=$1",
		1, nullptr, vals, nullptr, nullptr, 0);
	if (r == nullptr || PQresultStatus(r) != PGRES_COMMAND_OK) {
		if (r != nullptr)
			PQclear(r);
		return -1;
	}
	int n = atoi(PQcmdTuples(r));
	PQclear(r);
	return n == 1 ? 0 : -1;
}

static int
field_ok(const char *s)
{
	if (s == nullptr || s[0] == '\0')
		return 0;
	for (const char *p = s; *p != '\0'; p++) {
		if (*p == ' ' || *p == '\n' || *p == '\r')
			return 0;
	}
	return 1;
}

int
kpac_log_line(char *dst, size_t cap, time_t when,
	const char *user, const char *name, const char *version,
	const char *trust, int committed)
{
	if (dst == nullptr || cap == 0)
		return -1;
	if (!field_ok(user) || !field_ok(name) || !field_ok(version)
		|| !field_ok(trust))
		return -1;
	if (strcmp(trust, "unsigned") != 0 && strcmp(trust, "present") != 0
		&& strcmp(trust, "verified") != 0)
		return -1;
	struct tm tm;
	if (gmtime_r(&when, &tm) == nullptr)
		return -1;
	char stamp[32];
	if (strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &tm) == 0)
		return -1;
	int n = snprintf(dst, cap, "%s %s %s %s %s %s\n", stamp, user, name,
		version, trust, committed ? "commit" : "rollback");
	if (n < 0 || (size_t)n >= cap)
		return -1;
	return 0;
}
