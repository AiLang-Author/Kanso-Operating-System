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

/* A pool is three repos: the image (base-provides), the installed
   packages, and the packages the caller offers. The caller chooses
   what is available. This code does not open the network. */
typedef struct kpac_solv_pool kpac_solv_pool;

typedef struct kpac_solv_pkg {
	const char *name;
	const char *version;
	/* Installed packages only. "dependency" may be removed when nothing
	   needs it. NULL and any other text are "user". */
	const char *install_reason;
	const kpac_solv_dep *deps;
	size_t ndeps;
} kpac_solv_pkg;

#define KPAC_SOLV_JOB_INSTALL 1
#define KPAC_SOLV_JOB_REMOVE  2
#define KPAC_SOLV_JOB_UPDATE  3

typedef struct kpac_solv_job {
	int op; /* KPAC_SOLV_JOB_* */
	/* Install and remove name a package. Update names one package.
	   NULL or "*" with update means every installed package. */
	const char *name;
} kpac_solv_job;

#define KPAC_SOLV_ACT_INSTALL 1
#define KPAC_SOLV_ACT_UPGRADE 2
#define KPAC_SOLV_ACT_REMOVE  3

typedef struct kpac_solv_step {
	int action; /* KPAC_SOLV_ACT_* */
	char *name;
	char *version;
	/* "user", "dependency", or "nothing else uses it". */
	char *reason;
} kpac_solv_step;

typedef struct kpac_solv_result {
	kpac_solv_step *steps; /* dependencies first; removes run the other way */
	size_t nsteps;
	/* Solver sentences. Empty when the plan can be applied.
	   A conflict or a missing require leaves nsteps at 0. */
	char *problems;
} kpac_solv_result;

kpac_solv_pool *kpac_solv_pool_create(void);
void kpac_solv_pool_free(kpac_solv_pool *pool);

/* path NULL reads /usr/share/kanso/base-provides. A missing file adds
   one solvable, kanso_base = 2026.4. A file that is present but not
   the base-provides format returns -1 and adds nothing. 0 on success.
   One pool takes one base. */
int kpac_solv_pool_load_base(kpac_solv_pool *pool, const char *path);

/* 0 on success, -1 on a bad row or a second installed package of the
   same name. An available package may exist at more than one version. */
int kpac_solv_pool_add_installed(kpac_solv_pool *pool,
	const kpac_solv_pkg *pkgs, size_t n);
int kpac_solv_pool_add_available(kpac_solv_pool *pool,
	const kpac_solv_pkg *pkgs, size_t n);

/* Installed rows, every account. Skips kanso_base; the base file is
   that solvable. Needs the install_reason column. 0 on success. */
int kpac_solv_pool_load_installed(kpac_solv_pool *pool, PGconn *conn);

/* 0 when the solve finished. The plan then holds steps, or problem
   sentences and no steps. -1 on bad input; the plan is left empty.
   Does not set a disttype. Does not read solv/repo_haiku.h. */
int kpac_solv_plan(kpac_solv_pool *pool, const kpac_solv_job *job,
	kpac_solv_result *result);

/* The same solve as kpac_solv_plan, with one job per name. Every job
   has the same op. Update is one job. Install and remove may name
   several packages, and those names are the user's, not dependencies. */
int kpac_solv_plan_jobs(kpac_solv_pool *pool, const kpac_solv_job *jobs,
	size_t njobs, kpac_solv_result *result);
void kpac_solv_plan_free(kpac_solv_result *result);

/* 1 when candidate is a later version than installed, by the solver's own
   comparison. 0 when it is the same, older, or either is empty. */
int kpac_solv_version_newer(const char *installed, const char *candidate);

#ifdef __cplusplus
}
#endif

#endif
