# Update policy

## Version numbers

A Kanso version is **year.quarter**, with a fix number when there is one:

| Version | What it is |
|---|---|
| `2026.4` | The release for the fourth quarter of 2026 |
| `2026.4.1`, `2026.4.2` | Fixes to that release, published when they are ready |
| `2027.1` | The next quarterly release, and the first of a new year |

Kanso is released every quarter. Fixes between quarters raise only the last
number.

## The API and ABI hold for the whole year

Between `2026.1` and the last `2026.4` fix, an update does not change the API
or break the ABI. An app built for a 2026 release runs on every later 2026
release without being rebuilt.

Within a year an update may:

- fix bugs and security problems
- add new programs, functions and classes that leave the existing ones alone

Within a year an update may not:

- remove or rename an exported symbol, or change what its arguments mean
- change the size or layout of a public class or structure, or the order of
  its virtual functions
- change a library's soname, a message format or a database column that apps use

These wait for the first release of a new year.

### Extraordinary circumstances

The one exception is a problem that cannot be fixed any other way: a security
hole being used against people, lost or damaged user data, or a legal
requirement. Convenience, tidiness and a deadline are not reasons.

Then:

1. The owner decides, and the release notes say what breaks and why.
2. The break is as small as possible. Keep the old symbol working if it can be.
3. The affected apps are rebuilt and published first.
4. The system package names each app version that stops working, with
   `conflicts <app> < <first version that works>`, so the update is refused
   until that app is updated.

## What apps say

Every package says which release it was built for:

```
requires kanso_base >= 2026.4
```

This means "2026.4 and every later 2026 release". It does not promise anything
about 2027.

An app that was also tested on the next year's system says so with a second
line, and can then be installed before the system is updated:

```
requires kanso_base >= 2026.4
requires kanso_base < 2028
```

Published apps do not have to be packed again for this. The system package of a
new year carries a list, `/usr/share/kanso/tested-apps`, with the apps and
versions that were tested on it. An app on the list counts as ready.
`src/kanso/system/kanso-tested-apps.py` makes a first list from what each app
takes from the system libraries. That finds apps that need a rebuild. It does
not replace trying them.

The updater refuses a new year's system while an installed app is not ready for
it, and names the apps. It refuses an app made for an earlier year in the same
way.

## How a system update works

- The system is one signed package, `kanso-system`. It holds only the files
  that changed since the quarterly release, so each fix includes the earlier
  ones of that quarter.
- It is installed with System Update in Settings, or like any other package
  with the App Store or `kpac`, and needs the account's password. Restart to
  finish.
- It has to carry the Kanso signature and be newer than what is installed.
- The old files are kept in `/data/system/previous`. "Go back" in
  System Update, or removing `kanso-system`, goes back to them, once.
- A power cut during an update leaves the old version or the new one. The
  package helper puts it right at the next start.
- An update can retire a program of the image, as 2026.4.1 does with Pulse.
  Going back does not bring that program back.
- 2027.1 takes the old settings programs out of the menu and leaves their
  files, so going back to 2026.4 has them. A later 2027 update retires them.
- An app the user removed is not brought back, and an app updated from the App
  Store keeps the store's version.

Two version fields are in `/usr/lib/os-release`. `VERSION` is the full version.
`VERSION_ID` stays at `year.quarter`, because the App Store uses it to find its
catalogue.

### What it does not update

The kernel and its modules, the boot loader, PostgreSQL and the signing key are
refused. A mistake there can stop the computer from starting, and putting files
back would not help. They change with a full image. See
[plan/SYSTEM_UPDATE_STUDY.md](plan/SYSTEM_UPDATE_STUDY.md).

## Publishing an update

1. Build with `src/kanso/system/kanso-system-package.py`. It checks that no library
   lost an exported symbol.
2. Test going forward, going back, and a restart.
3. The owner signs and publishes it. Nobody else does.
