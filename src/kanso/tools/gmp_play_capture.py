#!/usr/bin/env python3
"""One report for the latest Iceweasel GMP attempt.

Reads the jail log from the last "gmp fence for iceweasel" banner and
prints the whole failure, not one line of it:

  fence policy, mapped-file snapshot count
  every fstatat deny and stale path
  seccomp violations grouped by syscall number
  broker handoff, UnknownError, Quit, key-system rejects
  kernel faults that name libkanso or the forkserver
  which fence inode each live iceweasel process has mapped

Exit 0 only when that session has a broker handoff, no fstatat deny,
no seccomp violation, and no UnknownError. Anything else is unfinished.
"""

import os
import sys
from collections import Counter

LOG = os.environ.get(
    "GMP_LOG", "/data/sandboxes/iceweasel/users/1000/tmp/iceweasel.log")
FENCE = "/usr/lib/libkanso-gmp-fence.so"


def last_session(path):
    start = 0
    with open(path, errors="replace") as fh:
        for i, line in enumerate(fh, 1):
            if "gmp fence for iceweasel" in line:
                start = i
    return start


def main():
    if not os.path.exists(LOG):
        print("no log", LOG)
        return 2
    start = last_session(LOG)
    denies = Counter()
    syscalls = Counter()
    mapped = []
    policy = []
    keys = []
    interesting = (
        "dlopen broker", "handed errno", "UnknownError", "Must be inside",
        "configuration not supported", "Exiting due to channel",
        "fstatat policy", "Sandbox:", "kanso-gmp-fence: cdm ",
        "kanso-gmp-fence: sig ", "kanso-gmp-fence: fatal-syscall",
    )
    with open(LOG, errors="replace") as fh:
        for i, line in enumerate(fh, 1):
            if i < start:
                continue
            s = line.rstrip()
            if "fstatat deny " in s or "fstatat stale " in s:
                denies[s.split("fstatat ", 1)[-1]] += 1
            elif "fstatat mapped " in s:
                mapped.append(s)
            elif "fstatat policy" in s:
                policy.append(s)
            if "Sandbox:" in s and "syscall " in s:
                num = s.split("syscall ", 1)[1].split(",", 1)[0]
                syscalls[num] += 1
            if any(k in s for k in interesting) and "fstatat deny" not in s:
                if len(keys) < 80:
                    keys.append("%d:%s" % (i, s[:240]))
    print("log", LOG)
    print("session_line", start)
    try:
        st = os.stat(FENCE)
        print("installed_fence inode", st.st_ino, "size", st.st_size)
    except OSError as err:
        print("installed_fence", err)
    print("live_mappings")
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        maps = "/proc/%s/maps" % name
        try:
            text = open(maps, errors="replace").read()
        except OSError:
            continue
        if "libkanso-gmp-fence.so" not in text:
            continue
        inode = "?"
        for row in text.splitlines():
            if "libkanso-gmp-fence.so" in row and "r-xp" in row:
                parts = row.split()
                if len(parts) > 4:
                    inode = parts[4]
                break
        comm = open("/proc/%s/comm" % name, errors="replace").read().strip()
        print("  pid", name, "comm", comm, "fence_inode", inode)
    print("policy")
    for row in policy:
        print(" ", row)
    print("mapped")
    for row in mapped:
        print(" ", row)
    print("fstatat_denies", sum(denies.values()), "unique", len(denies))
    for path, count in denies.most_common():
        print("  %dx %s" % (count, path))
    print("seccomp")
    if not syscalls:
        print("  none")
    for num, count in syscalls.most_common():
        print("  syscall", num, "count", count)
    print("events")
    for row in keys:
        print(" ", row)
    print("kernel")
    try:
        dmesg = os.popen("dmesg").read().splitlines()
    except OSError:
        dmesg = []
    shown = 0
    for row in dmesg:
        if "libkanso" in row or "forkserver" in row or "iceweasel" in row:
            if "general protection" in row or "segfault" in row or "traps:" in row:
                print(" ", row)
                shown += 1
    if shown == 0:
        print("  none")
    bad = bool(denies or syscalls)
    unknown = any("UnknownError" in row for row in keys)
    handed = any("dlopen broker" in row for row in keys)
    if bad or unknown or not handed:
        print("RESULT fail denies", sum(denies.values()),
              "violations", sum(syscalls.values()),
              "unknown", int(unknown), "broker", int(handed))
        return 1
    print("RESULT pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
