# Grok brief: the App Store app is organised like the web store

The owner's report: "there is no organization to the apps, the webstore has
organization, it is a big giant mess right now in the app."

The app (`src/kanso/apps/depot`, shown as App Store) and the web store
(https://kansoos.com/depot) read the same catalog:
`/api/depot/v1/packages?os_version=2026.4&arch=x86_64`. That is 141 packages,
and every one has `category`, `summary`, `ui_tier` and `ui_tier_label`. The
app shows only part of that data.

## What the app shows today (PC, 2026-12-20)

- It opens on "Installed": a flat table of about 100 base programs, listed
  by package id (`aboutsystem`, `kanso2048`, `icon-o-matic`).
- The columns are Name, Version, Size and State. There is no summary,
  category or tier.
- The category list has no "All" entry and no counts.
- The two detail boxes on the right stay empty until a row is selected.
- There are no featured apps.

## What the web store shows, and the app should match

1. **An "All" entry** at the top of the category list, which is where the
   app opens. Every category shows its count, as the web does:
   "System & Utilities (64)". Installed and Updates stay, under the
   categories, with their counts.
2. **Featured.** A "Featured" entry first, showing the web store's
   "Essential & Featured" picks.
   - Find out where the web store gets its 8 picks (the site's code or
     database). Bring them to the app through the catalog API, as a
     `featured` field or list, rather than hard-coding them in the app.
   - If the API cannot change in this lane, stop and report. Do not
     hard-code the list.
3. **Rows people can read.**
   - Columns: the app's icon, its name, the summary, category, version, size
     and state.
   - The name is the program's display name when the package has one
     (`display_name`, or the name in the app's `.rdef`). Otherwise it is the
     package id. Add `display_name` to the API if the web store has it.
4. **Tier filter.** A filter like the web store's: All, Kanso Native,
   Integrated Ports, CLI Tools. A popup above the table is enough.
5. **Details.**
   - With nothing selected, the right side shows the category's name and
     count, and does not show two empty boxes.
   - With a package selected, it shows: icon, name, version, tier, summary,
     description, size, the `kpac install <name>` line, and the Install or
     Remove button.
6. **Base programs.** These are the programs that come with the system and
   cannot be removed. They show "Built in", not "Installed", and are left
   out of "Installed" unless a filter asks for them. Then "Installed" lists
   what the user added (Iceweasel, Ardour, ...).
   - Use the same rule Deskbar uses for programs that cannot be removed
     (commit c71d71a).
7. Search still filters within the selected category and tier.

## Checks

Take a screenshot at each step, in the dev VM, with the 2026.4
`/etc/os-release` (the image fix is in `post-build.sh`; on an older VM
image, copy it in as root):

- The app opens on Featured or All, with 141 packages and counts beside
  each category.
- Every row has an icon (or the generic icon), a summary and a category.
- Each tier filter gives the web store's numbers: 132, 3 and 6.
- Selecting Ardour shows its details and Install. Selecting AboutSystem
  shows "Built in" and no Remove.
- Installed lists only the packages the user added.
- Offline (network off): the cached catalog still shows, and the status
  line says Offline.
- `ctest` for `depot` passes. Add tests for the count and filter functions
  in `Catalog.cpp`. `scripts/kanso-app-smoke.sh Depot` passes.

## Rules

- One function per operation. Files around 2000 lines: split
  `DepotWindow.cpp` if it grows past that.
- Keep the jail as it is. The app reaches only kansoos.com, through its
  existing HTTP code.
- Work on main. Commit as Ailang-author, bob@pop-os.lan, with no AI
  trailer, and stage named files only.
- Do not upload a new GitHub release image. The owner is holding it.
