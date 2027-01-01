#ifndef KANSO_KPAC_VFS_INTERNAL_H
#define KANSO_KPAC_VFS_INTERNAL_H

#include "../kpac_internal.h"

#include <string>
#include <vector>

/* Shared by activate.cpp and system_update.cpp. */

/* The real file for an absolute path. KANSO_PROG_ROOT moves it in tests. */
std::string kpac_vfs_disk(const std::string &path);
/* A file member's checked bytes. */
kpac_status kpac_vfs_member_bytes(const kpac *pkg, const KpacMember &m,
	std::vector<uint8_t> *raw);
/* The package name the image seeder gives /usr/bin/<base>. */
std::string kpac_vfs_package_for(const std::string &base);

#endif
