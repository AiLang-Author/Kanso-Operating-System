#!/usr/bin/env python3
"""Answers like kanso-settings, from the folder KANSO_FAKE_SETTINGS. A file
"down" in it stands for a database that does not answer."""
import os
import sys

root = os.environ["KANSO_FAKE_SETTINGS"]


def say(text, code=0):
    sys.stdout.write(text)
    sys.exit(code)


def line():
    return sys.stdin.readline().rstrip("\n")


if os.path.exists(root + "/down"):
    say("error\ndatabase error\n", 1)
verb = line()
if verb == "accounts":
    with open(root + "/accounts", encoding="utf-8") as f:
        rows = f.read().splitlines()
    say("names\n%d\n%s" % (len(rows), "".join(r + "\n" for r in rows)))
if verb in ("wifi-seen", "wifi-saw"):
    path = root + "/seen," + line()
    if verb == "wifi-saw":
        with open(path, "w", encoding="utf-8") as f:
            f.write(sys.stdin.read(int(line())))
        say("ok\n")
    rows = []
    if os.path.exists(path):
        with open(path, encoding="utf-8") as f:
            rows = [r for r in f.read().splitlines() if "\t" in r]
    say("names\n%d\n%s" % (len(rows), "".join(r + "\n" for r in rows)))
owner, app = line(), line()
head = "%s,%s," % (owner, app)
if verb == "list":
    names = sorted(n[len(head):] for n in os.listdir(root) if n.startswith(head))
    say("names\n%d\n%s" % (len(names), "".join(n + "\n" for n in names)))
path = root + "/" + head + line()
if verb == "get":
    if not os.path.exists(path):
        say("none\n")
    with open(path, encoding="utf-8") as f:
        value = f.read()
    say("value\n%d\n%s" % (len(value), value))
if verb == "del":
    if not os.path.exists(path):
        say("none\n")
    os.unlink(path)
    say("ok\n")
if os.path.exists(root + "/readonly"):
    say("error\ndatabase error\n", 1)
secret, kind, size = line(), line(), int(line())
if "wifi" in head and not head.startswith("system") and secret != "1":
    say("error\nnot secret\n", 1)
with open(path, "w", encoding="utf-8") as f:
    f.write(sys.stdin.read(size))
say("ok\n")
