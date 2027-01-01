# The system package

`kanso-system-package.py` makes `kanso-system`, the signed package that updates
an installed Kanso. [docs/UPDATE_POLICY.md](../../../docs/UPDATE_POLICY.md) has
the version and compatibility rules. The installer side is
`libs/libkpac/vfs/system_update.cpp`.

```
kanso-system-package.py --version 2026.4.1 --files <dir> --base <root> --out <dir>
```

- `--files` holds the changed files at their installed paths
  (`usr/lib/libtracker.so`).
- `--base` is the root of the release it updates. Libraries are compared with
  it, and its `base-provides` and `os-release` get the new version.

Build changed libraries from the source of the quarterly release plus the fix,
not from `main`. `main` may already hold changes for the next year.

`--updater <kpac-activate>` makes `kanso-updater` instead. Systems from before
2026.4.1 need it once, because their package helper refuses `kanso-system`.
