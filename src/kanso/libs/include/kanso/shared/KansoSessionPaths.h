/*
 * Where the signed-in account's media state lives. Sound, video and the
 * media servers run as the account, not as root: the runtime directory is
 * the session's own, and the saved audio settings belong to the account
 * under /var/kanso/audio/<uid>, which PID 1 creates at sign-in.
 */
#ifndef KANSO_SESSION_PATHS_H
#define KANSO_SESSION_PATHS_H

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <string>

namespace kanso_session {

// The session's runtime directory: $XDG_RUNTIME_DIR, or /run/user/<uid>.
inline std::string
RuntimeDir()
{
	const char* env = getenv("XDG_RUNTIME_DIR");
	if (env != NULL && env[0] != '\0')
		return env;
	char dir[64];
	snprintf(dir, sizeof(dir), "/run/user/%u", (unsigned)getuid());
	return dir;
}

// Sets XDG_RUNTIME_DIR to the session's runtime directory when it is unset.
inline void
EnsureRuntimeEnv()
{
	setenv("XDG_RUNTIME_DIR", RuntimeDir().c_str(), 0);
}

// RuntimeDir()/name.
inline std::string
RuntimeFile(const char* name)
{
	return RuntimeDir() + "/" + name;
}

// The account's audio settings directory, /var/kanso/audio/<uid>.
inline std::string
AudioDir()
{
	char dir[64];
	snprintf(dir, sizeof(dir), "/var/kanso/audio/%u", (unsigned)getuid());
	return dir;
}

// AudioDir()/name.
inline std::string
AudioFile(const char* name)
{
	return AudioDir() + "/" + name;
}

}  // namespace kanso_session

#endif  // KANSO_SESSION_PATHS_H
