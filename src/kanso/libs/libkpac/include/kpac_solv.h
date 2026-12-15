#ifndef KANSO_KPAC_SOLV_H
#define KANSO_KPAC_SOLV_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pg_conn PGconn;

typedef struct kpac_solv_dep {
	const char *package;
	const char *kind; /* provides, requires, conflicts, replaces, supplements */
	const char *name;
	const char *op; /* = >= > <= < != */
	const char *version;
} kpac_solv_dep;

/* 0 after the solve finishes. *missing is a malloc'd string of
   solver problem lines, empty when the installed set is consistent.
   The caller frees it. -1 on bad input, and *missing is left NULL.
   One virtual solvable kanso_base = 2026.4 is added unless a row
   already provides that. Does not set a disttype. Does not read
   solv/repo_haiku.h. */
int kpac_solv_missing(const kpac_solv_dep *rows, size_t nrow, char **missing);

/* The two INSERTs from the activation section. 0 on success, -1 on error.
   ON CONFLICT DO NOTHING, so a second call keeps the one row. */
int kpac_solv_ensure_base(PGconn *conn);

/* ensure_base, then load scope=system rows and solve. Same return as
   kpac_solv_missing. */
int kpac_solv_report(PGconn *conn, char **missing);

#ifdef __cplusplus
}
#endif

#endif
