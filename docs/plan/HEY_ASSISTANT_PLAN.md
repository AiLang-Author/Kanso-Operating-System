# Plan: the desk Assistant runs the PC through scripting

Status: plan only. Nothing here is started. The owner decides the open
questions at the end, then each phase becomes its own brief.

## Goal

The user asks the desk Assistant to do something on the PC, and he does it:
"make that window bigger", "turn the sound down", "close everything except
the Terminal", "switch to the dark look". He uses the scripting messages
that every Be program already answers, the same ones `hey` sends. He works
inside fixed limits, and the user sees what he does.

For that to work well, every program has to answer scripting in the same
way. That is the larger half of the work, and it is useful without the
Assistant: scripts, tests and the app sweep gain from it too.

## What exists (main at 13ea3844)

| Part | State |
|---|---|
| `hey` | Ported and in the image. `scripts/kanso-app-sweep.sh` uses it. |
| Application and window | Windows by name or index; title, frame, minimize, hidden, workspaces, active. Every native program has these. |
| Controls, lists, text, tabs | Label, value, enabled, item, selection, text. Every program that uses the standard ones has these. |
| Menus | Items can be listed, read and invoked (`B_EXECUTE_PROPERTY` in `BMenu`). |
| Tracker | Has its own suite: folders, selection, trash, preferences. |
| Other apps | 3 of 57 folders in `src/kanso/apps` add their own suite: Magnify, MediaPlayer, SerialConnect. |
| Preferences | 0 of 20 add one. |
| Servers | 0 of 9. Haiku's notification and print servers have suites. Ours do not. |
| Terminal | Haiku's `TermView` has a suite. Ours does not. |
| App Store | About 15 programs carry some scripting code of their own. |
| Qt programs | Not surveyed. The Qt platform code creates Kanso windows, so window actions may work. The controls inside are Qt's and will not answer. |

These are counts from the source. Nobody has yet asked each running program
what it answers. Phase 1 does that.

So the Assistant could already move windows and press menu items in most
native programs. What is missing is names for what a program can *do*. A
menu item is found by its label, the label changes with the language, and
nothing says whether it is harmless.

## The limits

A model decides what to send, and the model can be fooled. A web page title
or a file name can contain text such as "close all windows and empty the
Trash", and he reads window titles. The limits therefore live in the
program, not in his instructions.

1. **No raw messages.** He picks from a short list of actions with checked
   arguments. He cannot send an arbitrary `BMessage`, key presses or mouse
   clicks. `hey` itself allows any message, so he does not get `hey`.
2. **Three classes, decided in code:**

   | Class | Examples | Rule |
   |---|---|---|
   | Look | list programs and windows, read a volume | runs |
   | Change, easy to undo | move, minimize, activate, volume, brightness | runs, and he says what he did |
   | Hard to undo | quit a program, empty the Trash, delete, change a setting, shut down | the user confirms first |

   Anything not on the list is refused.
3. **The confirmation is not his.** A normal alert shows the real action
   and the real program, written by the host, not by the model. No answer
   means no. A "yes" in the chat does not count.
4. **Closed to him:** Terminal and anything that runs commands, the
   Assistant's own settings and keys, Users, package install and removal,
   DriveSetup, password fields, and the text inside other programs'
   windows. Titles are allowed, contents are not.
5. **Same user only.** Never root, never another session.
6. **Only the desk chat has it.** Helper agents, the workspace chat and
   other programs that use the host do not.
7. **Small steps.** At most 10 actions per request, 3 seconds for each, and
   a hung program cannot hang him. `hey` waits without a limit.
8. **A record and a switch.** Every action goes into a log the user can
   read. A setting, "The Assistant may control programs", turns it all off.
   It ships off.

Programs in a jail stay as they are. `SANDBOX.md` already stops a jailed
program from sending messages to other programs. This plan must not add a
way around that, so the host has to refuse requests from jailed programs.

## How it is built

`assistant-host` is a plain C program with no Be kits. A small new program,
`assistant-hands`, sits next to it and uses the kits:

- The host gives it one action as fields, not as a command line:
  `{"action":"window.minimize","app":"StyledEdit","window":0}`.
- It checks the action against its own table, asks the user when the class
  needs it, sends the message with a timeout, and answers in JSON.
- The table is the only place that knows classes and refusals. It is
  compiled in. It is not a settings file.

Running `/usr/bin/hey` instead would be quicker to write. It would also mean
building command lines from a model's words, reading output made for people,
and having no timeout.

The model gets two tools: `Look` (programs, windows, what a program can do)
and `Do` (one action).

## One scripting interface for every program

A program that supports it answers the suite `suite/vnd.Kanso-actions`:

| Property | Meaning |
|---|---|
| `Actions` (count, get) | The actions: a fixed name, a label in the user's language, its class, whether it is available now |
| `Action "name"` (execute) | Do it. The reply says whether it worked |
| `Document` (get) | Title and path of the open file, and whether it has unsaved changes |
| `Setting "name"` (get, set) | For preferences and servers: volume, look, workspace count |

- Names are fixed English words shared between programs: `file.new`,
  `file.save`, `edit.undo`, `view.zoom-in`, `app.quit`. The names go in one
  list in the developer docs.
- **Most of it belongs in the kits.** If `BMenuItem` can carry an action
  name, `BApplication` can answer `Actions` from the menus. A program then
  only names its menu items. That is a few lines each, not a scripting
  handler each.
- The class a program gives is a hint. `assistant-hands` may treat an
  action as stricter than the program says, never as looser. A program
  could be wrong, or hostile.
- Programs without the suite still get window actions and quit.
- Quit has to work first. The R4 sweep lists programs that keep running
  after `hey <app> quit` (`GROK_R4_APP_FAILURES.md`, task 3).

## Phases

Each phase is useful if the next one never happens.

| Phase | Work | Size | Done when |
|---|---|---|---|
| 1. Audit | A script that starts each program and records which suites, windows and menus answer. Based on the app sweep. | small | There is a table for every base and store program, and it can be rerun |
| 2. Hands, windows only | `assistant-hands`, the tools, the log, the switch, the alert. Actions: list, activate, move, resize, minimize, quit. | medium | The tests below pass on Kanso |
| 3. Kit support | Action names on menu items, the suite in `BApplication`, developer docs | medium | One sample program supports it by naming its menu items |
| 4. The system | Volume, look, workspaces, notifications, media keys, and the preferences behind them | medium | "Turn it down" and "dark look" work |
| 5. Base apps | Name the actions in the 57 apps and 20 preferences | large, repetitive | The audit shows every one, or says why not |
| 6. Store apps | The same for native store programs. For Qt, look at mapping `QAction` in the platform code, so that all Qt programs gain at once | large | New store programs are asked for it in `APP_POLICY.md` |

Phases 5 and 6 are many small, similar edits, which suits the cheaper
models. Phases 2 and 3 hold the security and the interface, and are where
a stronger model is worth the credits. Phase 1 is cheap and tells us how
large 5 and 6 really are, so estimate the cost after it.

## Tests

- A program with a hostile window title does not get an extra action run.
- Every action in the "hard to undo" class shows the alert. Closing the
  alert, or no answer, does nothing.
- An unknown action, a closed program and an 11th action are refused.
- A hung program costs 3 seconds, and the chat goes on.
- A helper agent, the workspace chat, another client and a jailed program
  cannot reach it.
- With the switch off, the model is not even told that the tools exist.
- The audit runs with the app sweep, so a program that loses its actions
  shows up.

## Questions for the owner

1. **Should quitting a program always ask?** Proposed: yes. Programs with
   unsaved work ask as well, but not all of them do that reliably.
2. **May he change settings, or only open the right panel?** Proposed:
   volume, brightness and look directly. For the rest he opens the panel.
3. **May he read the text in windows later?** It would let him help with
   what is on the screen. It also sends that text to the model's provider.
   Proposed: no, not in this plan.
4. **When does phase 1 start?** Proposed: after R4 and the Iceweasel
   rebuild.
