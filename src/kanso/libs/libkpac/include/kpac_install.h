#ifndef KANSO_KPAC_INSTALL_H
#define KANSO_KPAC_INSTALL_H

#include "kpac_solv.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One installed package the caller already has. Its requires come from
   the catalog row with the same name and version. NULL reason is user. */
typedef struct kpac_install_installed {
	const char *name;
	const char *version;
	const char *install_reason;
} kpac_install_installed;

/* A file the plan says to fetch. The catalog picked it. The helper
   does not trust this list. */
typedef struct kpac_install_download {
	char *name;
	char *version;
	char *filename;
	char *sha256;
	uint64_t size_bytes;
} kpac_install_download;

typedef struct kpac_install_view {
	kpac_solv_result plan;
	kpac_install_download *downloads;
	size_t ndownloads;
	uint64_t download_bytes;
	/* One sentence for the window or the terminal. */
	char *sentence;
} kpac_install_view;

/* Load catalog JSON (the cached store catalog) into a new pool, plan
   the job, and fill the downloads and the sentence. base_path NULL
   reads /usr/share/kanso/base-provides. 0 on success. -1 on bad input,
   and *view is left empty. A conflict or a missing require is success
   with no steps and no downloads; the sentence is the problem. */
int kpac_install_plan_catalog(const char *base_path, const char *json,
	size_t njson, const kpac_install_installed *installed,
	size_t ninstalled, const kpac_solv_job *job, kpac_install_view *view);

/* One solve for every job. The jobs share an op. The sentence names
   each of them, and a package they pull in is "also installs". */
int kpac_install_plan_catalog_jobs(const char *base_path, const char *json,
	size_t njson, const kpac_install_installed *installed,
	size_t ninstalled, const kpac_solv_job *jobs, size_t njobs,
	kpac_install_view *view);

void kpac_install_view_free(kpac_install_view *view);

#ifdef __cplusplus
}
#endif

#endif
