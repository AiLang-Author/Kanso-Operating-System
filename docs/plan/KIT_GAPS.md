# Gaps in the system kits

Some small store apps only existed to work around something the system does not
do. Those apps are removed from the store. This is what the system should do
instead.

| Gap | Where it belongs | App removed 2026-12-25 |
|---|---|---|
| The clipboard holds one item. There is no history, and nothing is kept after a restart. ClipUp kept several clips and opened them with Cmd+Shift+V. | Clipboard (`src/kanso/kits/app/Clipboard.cpp`) and Deskbar | ClipUp |
| Bookmarks cannot be brought in from, or sent to, another browser through the system. | Iceweasel's own import and export, checked on Kanso | bookmarkconverter |
| Deskbar can minimize one program's windows, but not every window at once, and there is no shortcut for it. | Deskbar | MinimizeAll |
| Contacts cannot be imported from or exported to vCard files. | The People file support | people2vcard, vcard2people |

## Debugger

A project of its own, not a small gap. The debugger has to be rebuilt and
connected to the current kernel, glibc and GCC 13. DebugMonitor in the store
starts but opens no window, and waits for this.
