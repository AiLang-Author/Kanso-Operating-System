#ifndef KANSO_KPAC_CLI_LAUNCH_H
#define KANSO_KPAC_CLI_LAUNCH_H

#include "kpac.h"

#include <string>
#include <utility>
#include <vector>

struct kpac;

/* Temps are unlinked by the caller if activation fails before COMMIT.
   Publish renames them after COMMIT. Retire drops a package's links. */
struct KpacLaunchStage {
	std::vector<std::string> temps;
	std::vector<std::pair<std::string, std::string> > renames;
	std::vector<std::string> retire;
};

/* blob_uuids is one entry per TOC member. A launch names the member
   whose uuid is stored in the index. No program bytes are written. */
kpac_status kpac_launch_stage(const kpac *pkg,
	const std::vector<std::string> &blob_uuids, KpacLaunchStage *out);
kpac_status kpac_launch_publish(const KpacLaunchStage *stage);
kpac_status kpac_launch_retire(const char *package);

#endif
