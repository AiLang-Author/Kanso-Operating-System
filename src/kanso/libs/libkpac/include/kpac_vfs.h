#ifndef KANSO_KPAC_VFS_H
#define KANSO_KPAC_VFS_H

#include "kpac.h"

#include <libpq-fe.h>

#ifdef __cplusplus
extern "C" {
#endif

/* scope NULL means system. blob_dir NULL means /data/blobs.
   kpac_path NULL means the packages-directory text path. Stored as text.
   The archive is not a files node and not a blob. */
typedef struct kpac_activate_opts {
	const char *scope;
	const char *blob_dir;
	const char *kpac_path;
} kpac_activate_opts;

kpac_status kpac_activate(PGconn *conn, const kpac *pkg,
	const kpac_activate_opts *opts);

/* blob_dir NULL means /data/blobs. Unlinks unreferenced blobs only after
   COMMIT. Does not call UUID_Delete. */
kpac_status kpac_deactivate(PGconn *conn, const char *package_name,
	const char *blob_dir);

#ifdef __cplusplus
}
#endif

#endif
