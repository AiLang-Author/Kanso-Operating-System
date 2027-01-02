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

A new quarter, such as 2027.1, takes the release before it as `--base`. In a
new year libraries may lose symbols, so it also needs `--tested`, the list that
`kanso-tested-apps.py` makes. `--retire` names each program it drops.

For a fix, build changed libraries from the source of the quarterly release,
not from `main`. `main` may already hold changes for the next year.

`--updater <kpac-activate>` makes `kanso-updater` instead. Systems from before
2026.4.1 need it once, because their package helper refuses `kanso-system`.
