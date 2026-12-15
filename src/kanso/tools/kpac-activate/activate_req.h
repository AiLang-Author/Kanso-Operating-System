#ifndef KANSO_KPAC_ACTIVATE_REQ_H
#define KANSO_KPAC_ACTIVATE_REQ_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pg_conn PGconn;

/* 0 while the accepted Ed25519 public key is unnamed. The helper calls
   this. Status 11 is not returned, and packages.trust is not set to
   verified, until a named key makes this return 1. */
int kpac_helper_have_key(void);

/* 0 and fills user, path, and a password pointer into buf.
   8 when the request is not exactly:
     ACTIVATE <username> <absolute-path>\n
     PASS <password>\n
   username is [A-Za-z0-9_]{1,32}. The password is 1..128 bytes and
   contains no newline. Any byte after the password line is status 8.
   pass points into buf. The caller wipes buf. */
int kpac_req_parse(const char *buf, size_t n,
	char *user, size_t user_cap,
	char *path, size_t path_cap,
	const char **pass, size_t *pass_len);

/* 0 when uid is 0 or uid >= 1000. 7 otherwise. */
int kpac_peer_status(uid_t uid);

/* 10 when the path is missing or not a regular file. 0 when it is.
   A symlink is not a regular file. */
int kpac_helper_file_status(const char *path);

/* have_key 0: return 0 and set *trust to NULL. The library writes
   unsigned or present. have_key nonzero: return 11 unless present is
   true and verify_rc is 1. On success *trust is "verified". */
int kpac_sig_gate(int have_key, int present, int verify_rc,
	const char **trust);

/* One reply line, then the STATUS trailer. Returns the byte count,
   or -1 when the buffer is too small. */
int kpac_reply_text(char *dst, size_t cap, int status);

/* 0 when the query returns a row. 9 when it returns no row.
   -1 when the query itself fails. The password is a query parameter.
   This function does not log it. */
int kpac_helper_auth(PGconn *conn, const char *user, const char *pass);

/* Sets packages.trust to verified for name. 0 when one row changes. */
int kpac_helper_mark_verified(PGconn *conn, const char *name);

/* One log line: time, username, package name, version, trust, and
   commit or rollback. No password argument. 0 on success, -1 when a
   field is empty or contains a space or newline. */
int kpac_log_line(char *dst, size_t cap, time_t when,
	const char *user, const char *name, const char *version,
	const char *trust, int committed);

#ifdef __cplusplus
}
#endif

#endif
