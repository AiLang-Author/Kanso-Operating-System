#include "activate_req.h"

#include <libpq-fe.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <sys/stat.h>

int
kpac_helper_have_key(void)
{
	/* Gate 6 of the signature rule. The key is still unnamed. */
	return 0;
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

int
kpac_req_parse(const char *buf, size_t n,
	char *user, size_t user_cap,
	char *path, size_t path_cap,
	const char **pass, size_t *pass_len)
{
	if (buf == nullptr || user == nullptr || path == nullptr
		|| pass == nullptr || pass_len == nullptr)
		return 8;
	for (size_t i = 0; i < n; i++) {
		if (buf[i] == '\0')
			return 8;
	}
	if (user_cap < 33 || path_cap < 2)
		return 8;
	*pass = nullptr;
	*pass_len = 0;
	user[0] = '\0';
	path[0] = '\0';

	const char *nl1 = nullptr;
	for (size_t i = 0; i < n; i++) {
		if (buf[i] == '\n') {
			nl1 = buf + i;
			break;
		}
	}
	if (nl1 == nullptr)
		return 8;
	const char *nl2 = nullptr;
	for (const char *p = nl1 + 1; p < buf + n; p++) {
		if (*p == '\n') {
			nl2 = p;
			break;
		}
	}
	if (nl2 == nullptr)
		return 8;
	if ((size_t)(nl2 + 1 - buf) != n)
		return 8;

	static const char kAct[] = "ACTIVATE ";
	if ((size_t)(nl1 - buf) < sizeof(kAct) - 1
		|| memcmp(buf, kAct, sizeof(kAct) - 1) != 0)
		return 8;
	const char *u = buf + (sizeof(kAct) - 1);
	size_t ulen = 0;
	while (u + ulen < nl1 && user_char((unsigned char)u[ulen]))
		ulen++;
	if (ulen < 1 || ulen > 32 || u + ulen >= nl1 || u[ulen] != ' ')
		return 8;
	const char *path_b = u + ulen + 1;
	size_t plen = (size_t)(nl1 - path_b);
	if (plen < 1 || path_b[0] != '/' || plen >= path_cap)
		return 8;
	memcpy(user, u, ulen);
	user[ulen] = '\0';
	memcpy(path, path_b, plen);
	path[plen] = '\0';

	static const char kPass[] = "PASS ";
	const char *line2 = nl1 + 1;
	size_t line2_n = (size_t)(nl2 - line2);
	if (line2_n < sizeof(kPass) - 1
		|| memcmp(line2, kPass, sizeof(kPass) - 1) != 0)
		return 8;
	const char *pw = line2 + (sizeof(kPass) - 1);
	size_t pw_n = (size_t)(nl2 - pw);
	if (pw_n < 1 || pw_n > 128)
		return 8;
	*pass = pw;
	*pass_len = pw_n;
	return 0;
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
