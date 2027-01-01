#ifndef KANSO_KPAC_ACTIVATE_REQ_H
#define KANSO_KPAC_ACTIVATE_REQ_H

#include "kpac.h"

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pg_conn PGconn;

enum {
	KPAC_OP_NONE = 0,
	KPAC_OP_INSTALL = 1,
	KPAC_OP_REMOVE = 2,
	KPAC_OP_LIST = 3,
	KPAC_OP_PLAN = 4,
	KPAC_OP_APPLY = 5
};

/* Same numbers as the solver job ops. This header does not include
   the solver, so the parse tests do not link it. */
#define KPAC_REQ_JOB_INSTALL 1
#define KPAC_REQ_JOB_REMOVE  2
#define KPAC_REQ_JOB_UPDATE  3

#define KPAC_HELPER_MAX_FILES 64

/* 1 when /usr/share/kanso/keys/kanso-packages-2026.pub is exactly 32
   bytes. A missing file is not a loaded key, so this stays 0 and
   kpac_helper_key_status is 11. */
int kpac_helper_have_key(void);

/* 1 when path is a regular file of exactly 32 bytes, copied to out.
   11 when the path is missing, not a regular file, or not 32 bytes.
   KPAC_TEST_UNSIGNED, which the image build does not set, returns 0
   for a missing path. out is left unchanged unless the return is 1. */
int kpac_helper_key_file(const char *path, uint8_t out[32]);

/* Cached kpac_helper_key_file of the image public key. */
int kpac_helper_key_status(void);

/* 1 when path is exactly 32 bytes, copied to out. 0 otherwise.
   out is left unchanged on failure. */
int kpac_helper_read_key(const char *path, uint8_t out[32]);

/* 0 when the trailer key id is kanso-packages-2026 and the signature
   verifies with key. 11 when the flag is clear, the key id differs,
   or the signature does not match. A corrupt trailer does not reach
   this: kpac_open already returned KPAC_ERR_FORMAT. */
int kpac_helper_signature_status(const kpac *pkg, const uint8_t key[32]);

/* Copies the image public key. 0 when kpac_helper_have_key is 0. */
int kpac_helper_copy_key(uint8_t out[32]);

/* 0 and fills op.
   INSTALL is exactly:
     INSTALL <username>\n
     PASS <password>\n
   REMOVE is exactly:
     REMOVE <username> <name>\n
     PASS <password>\n
   LIST is exactly:
     LIST\n
   PLAN is exactly three lines, with no password:
     PLAN <username>\n
     JOB install|remove|update <name>\n
     FILES <count>\n
   APPLY is exactly four lines:
     APPLY <username>\n
     PASS <password>\n
     JOB install|remove|update <name>\n
     FILES <count>\n
   username is [A-Za-z0-9_]{1,32}. name matches a package name.
   "*" is a name only for JOB update. count is 0..64.
   The password is 1..128 bytes and contains no newline. Any other
   byte, including an old ACTIVATE line, is status 8. pass points
   into buf for INSTALL, REMOVE, and APPLY. The caller wipes buf.
   job is a KPAC_REQ_JOB_* value, or 0 when the request is not PLAN
   or APPLY. file_count is -1 in that same case. */
int kpac_req_parse(const char *buf, size_t n, int *op,
	char *user, size_t user_cap,
	char *name, size_t name_cap,
	const char **pass, size_t *pass_len,
	int *job, int *file_count);

/* Read one request from fd into buf. pkg_fds holds the SCM_RIGHTS
   fds, up to pkg_cap. Further fds are closed. fd_count is how many
   arrived, including ones that were closed. 0 when the read finished.
   8 when a trailer byte arrived, more than KPAC_HELPER_MAX_FILES fds
   arrived, or the control message was truncated. On 8 and on a socket
   error the stored fds are closed. -1 on a socket error. */
int kpac_req_recv(int fd, char *buf, size_t cap, size_t *out_n,
	int *pkg_fds, int pkg_cap, int *fd_count);

/* 0 when the fd count matches op. 10 when INSTALL brought no fd.
   8 when the count is otherwise wrong. PLAN and APPLY are 0 here;
   kpac_req_apply_fds checks their count. */
int kpac_req_fd_status(int op, int fd_count);

/* 0 when declared is 0..KPAC_HELPER_MAX_FILES and equals got.
   8 otherwise. */
int kpac_req_apply_fds(int declared, int got);

/* 0 when every requires line is kanso_base and at least one is
   present. 12 otherwise. Other resolvable kinds are ignored. */
int kpac_helper_requires_status(const kpac *pkg);

/* 0 when uid is 0 or uid >= 1000. 7 otherwise. */
int kpac_peer_status(uid_t uid);

/* 10 when the path is missing or not a regular file. 0 when it is.
   A symlink is not a regular file. The install path does not call
   this: INSTALL carries an open fd. */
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

/* LIST: the installed rows and the status line, written to fd. The caller
   plans from them, and a plan with a package named kanso_base is refused,
   so that row stays out. 0 on success. */
int kpac_helper_list(int fd, PGconn *conn);

/* PLAN (dry_run nonzero) or APPLY. Fills reply and returns 0.
   Authentication stays with the caller. have_key 1 verifies every
   file with key before anything is staged. have_key 0 is accepted
   only by a KPAC_TEST_UNSIGNED build. The fds stay open. */
int kpac_helper_apply(PGconn *conn, int dry_run, int job,
	const char *job_name, int *fds, int nfds,
	const uint8_t *key, int have_key,
	char *reply, size_t reply_cap);

#ifdef __cplusplus
}
#endif

#endif
