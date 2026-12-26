# Deskbar category cleanup for all packages

After the Deskbar menu split (de2f2f86), apps are placed in
Internet & Networking, Graphics & Media, Productivity, and System.
Every base-image app already maps correctly through
`src/kanso/data/deskbar/categories`. Installed packages do not:
the repacked Haiku HPKGs and the Kanso-Ports builds all end up in
a flat "Applications" section. The menu shows them in the wrong
place, or not at all when the section doesn't exist.

## Root cause

Three separate packaging paths produce the section field, and all
three default to "Applications":

1. **cmake: `kanso_package_program`** — `KansoPackage.cmake:441`
   falls back to `set(section "Applications")` when the binary is
   not in `src/kanso/data/deskbar/categories`.
2. **kpac-repack-app.py** — reads applet lines from the original
   Haiku HPKG; those packages all say `Applications`.
3. **kpac-port.sh** — writes `kind cli` and no applet line at all.
   The activate helper then has nothing to INSERT.

## What to do

### 1. kpac-repack-app.py: add a section-rewrite map

Add a dict near the top of the file:

```python
SECTION_MAP = {
    "drumku":            "Graphics & Media",
    "namku":             "Graphics & Media",
    "kasen":             "Graphics & Media",
    "namp":              "Graphics & Media",
    "ardour":            "Graphics & Media",
    "telegram-desktop":  "Internet & Networking",
    "libreoffice":       "Productivity",
}
```

In both `write_meta` (line 611) and `write_bumped_meta` (line 829),
after reading the applet lines, rewrite the section field:

```python
new_section = SECTION_MAP.get(name)
if new_section:
    rewritten = []
    for line in applets:
        parts = line.split("\t")
        if len(parts) >= 4:
            parts[1] = new_section
        rewritten.append("\t".join(parts))
    applets = rewritten
```

If a name is in APPS but not in SECTION_MAP, fail the build
(`die()`). Every GUI app must have a section.

### 2. kpac-port.sh: add section and menu variables

After the existing `net=no` default (line 127), add:

```sh
section=
menu=
```

After the kanso.build is sourced (line 131), validate:

```sh
case "$section" in
""|internet|media|productivity|system|applets|preferences|demos) ;;
*) echo "kpac-port: bad section '$section'" >&2; exit 1 ;;
esac
```

When writing the meta file (lines 320–330), if `section` is set
emit the applet line. The `kind` changes from `cli` to `gui`:

```sh
if [ -n "$section" ]; then
    # Map short names to Deskbar display names.
    case "$section" in
    internet) full="Internet & Networking" ;;
    media)    full="Graphics & Media" ;;
    productivity) full="Productivity" ;;
    system)   full="System" ;;
    applets)  full="Desktop applets" ;;
    preferences) full="Preferences" ;;
    demos)    full="Demos" ;;
    esac
    printf 'kind gui\n' >> "$meta"
    bin=${menu:-$(basename "$(find "$STAGE/usr/bin" -maxdepth 1 -type f -perm -0100 | head -1)")}
    printf 'applet\t%s\t%s\t/usr/bin/%s\n' "$full" "$bin" "$bin" >> "$meta"
else
    printf 'kind cli\n' >> "$meta"
fi
```

Replace line 326 (`printf 'kind cli\n'`) with the block above.

### 3. KansoPackage.cmake: fail instead of defaulting

At line 441, change:

```cmake
    set(section "Applications")
```

to:

```cmake
    message(FATAL_ERROR
        "kanso_package_program(${ARG_OUTPUT}): add it to "
        "src/kanso/data/deskbar/categories or skip it")
```

This catches any new app that forgets to declare a category.

### 4. Update kanso.build files in Kanso-Ports

Every existing port that is a GUI app needs `section=` in its
kanso.build. The six that exist today (all CLI) don't need it:

| Port | Category |
|------|----------|
| fzf | CLI (no change) |
| fd | CLI (no change) |
| ncdu | CLI (no change) |
| btop | CLI (no change) |
| 7zip | CLI (no change) |
| mtr | CLI (no change) |

Future GUI port builds will fail if they omit `section=`, because
kpac-port.sh writes no applet line without it and the absence
makes the app invisible in the menu.

### 5. Repackage the APPS list

After the SECTION_MAP change, re-run `kpac-repack-app.py` on
all seven repacked packages. Verify each output .kpacmeta has the
right section:

```sh
kpac info *.kpac | grep '^applet'
```

Expected:

```
applet	Graphics & Media	DRUMku	/usr/bin/DRUMku
applet	Graphics & Media	NAMku	/usr/bin/NAMku
applet	Graphics & Media	Kasen	/usr/bin/Kasen
applet	Graphics & Media	NAMP	/usr/bin/NAMP
applet	Graphics & Media	Ardour8	/usr/bin/Ardour8
applet	Internet & Networking	Telegram	/usr/bin/Telegram
applet	Productivity	LibreOffice	/usr/bin/soffice
```

Exact binary names may differ — read the existing applet line
to get the correct name and exec path, then only change field [1]
(the section).

### 6. Do not publish yet

Build the packages but do NOT run `App-Store-Scripts-Tools-Packager/kpac-publish.sh`.
The packages go to 2026.4 only after the owner reads this report
and signs off. Leave the built packages in `~/kanso-kpac-out/`.

## Other apps in the base categories file

These are already correct. No action needed:

- WonderBrush, Cinema, Vision, Iceweasel, Mailhound — base-image
  apps; their categories are in `src/kanso/data/deskbar/categories`.
- LocalSend, LANterna, TeslaViewer, Moe, SotoPortego, Atomo123 —
  if they are cmake-built apps, they go through the categories
  file. If they are ports, they need kanso.build `section=` lines
  when their ports are created. Add them to the categories file or
  to SECTION_MAP as appropriate when they are packaged.

## Menu refresh

A separate fix (pending commit) makes FileTree bump its generation
counter when kpac-activate installs or removes a package.
Previously, the Deskbar menu only updated after a reboot.
