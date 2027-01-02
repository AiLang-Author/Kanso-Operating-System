// The program a jailed window belongs to, as the user knows it.
#ifndef KANSO_DESKBAR_JAILED_APP_H
#define KANSO_DESKBAR_JAILED_APP_H

struct JailedApp {
	const char* jail;       // catalog id
	const char* signature;  // of the program in the Deskbar menu
	const char* name;
	const char* program;    // its file, which has the icon
};

// cgroup is the text of /proc/<pid>/cgroup. kanso-jaild names the group
// "/kanso/session-<uid>/jail-<catalog id>-<pid>", and a jailed program
// cannot leave it. NULL: not one of the jails Deskbar has a name for.
const JailedApp* JailedAppForCgroup(const char* cgroup);

// The same for a running team.
const JailedApp* JailedAppForTeam(int team);

const JailedApp* JailedAppForSignature(const char* signature);

#endif
