#ifndef KANSO_GMP_FENCE_H
#define KANSO_GMP_FENCE_H

#ifndef KANSO_GMP_FENCE_PREFIX
#define KANSO_GMP_FENCE_PREFIX "/root/.config/mozilla/firefox"
#endif

/* Widevine 4.10.3112.0 is 21 MiB. Headroom for one newer CDM, then stop. */
#ifndef KANSO_GMP_FENCE_MAX
#define KANSO_GMP_FENCE_MAX (48u * 1024u * 1024u)
#endif

/* A fenced plugin path is one named GMP shared object under the browser
 * profile. Anything else is not our business.
 *
 * kanso_gmp_fence_seal copies a path that matches into a sealed memfd and
 * returns that fd. The home file is never mapped executable. Returns -1
 * when the path is not a fence path (errno ENOENT) or the file is refused
 * (errno says why). */
int kanso_gmp_fence_matches(const char* path);
int kanso_gmp_fence_seal(const char* path);

#endif
