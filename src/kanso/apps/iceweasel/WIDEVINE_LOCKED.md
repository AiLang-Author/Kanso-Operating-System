# LOCKED: Widevine in Iceweasel. Do not touch.

Widevine plays on the real PC with Iceweasel 153.5.8 (owner confirmed,
2026-12-25). The pieces below are what makes it work. Do not edit,
reorder, simplify, revert or drop them without the owner's written OK for
that exact change. This applies to people and to agents (Grok, Claude).

## The locked pieces

1. `patches/0001-kanso-widget.patch`, widget/kanso/components.conf: the
   nsAppShell entry says
   `ALLOW_IN_GPU_RDD_VR_SOCKET_UTILITY_AND_GMPLUGIN_PROCESS`.
   This was the bug. Without GMPLUGIN a plugin process has no event loop
   and exits right after InitializeCdmModule.
2. `patches/0010-widevine-noexec-LOCKED.patch`: loads the downloaded CDM
   from a sealed memfd, because the jail mounts the home noexec, and
   answers the CDM's fstatat calls in the sandbox. It also carries the
   InitGMPContentChild change and the kanso-gmp log lines. Those are not
   known to be needed, but this is the exact code that was tested.
3. The jail stays as it is: home noexec, /usr/lib read-only.
4. Google's libwidevinecdm.so is used unmodified. Keep it that way.

## If Widevine breaks

Test ClearKey first (Mozilla's own plugin, no DRM). If ClearKey fails too,
the port is at fault, not Widevine. Check piece 1 before anything else.

These were chased and were not the cause: seccomp, fstatat, machine-id,
/dev/shm, libc, the gmp-fence LD_PRELOAD, the CDM file, keys. 153.5.8 does
not use the gmp-fence preload. Do not bring it back.

A streaming service may refuse a self-built browser because it has no
Google host signature. That is the service's policy. Do not work around it.

## Before you commit anything in this folder

    sh src/kanso/apps/iceweasel/tests/check_widevine_lock.sh

It must print PASS. If it fails, undo your change. Do not edit the check.

Working files, sha256: libxul.so a97d0540948324a5...,
libmozsandbox.so 9b9a4edf5a7eb624...
