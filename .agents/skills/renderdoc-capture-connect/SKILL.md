---
name: renderdoc-capture-connect
description: Start a title through its launcher and connect Bread's capture module to the process that owns the graphics device, moving through later attach points until a live connection exists.
metadata:
  replaylab-category: capture
  replaylab-version: "1"
---

# Capture connect

Load this Skill once per conversation. If it is already in the context, the text above this
section is still valid — re-reading it does not add information and costs a full round trip.
Read a reference file only when the current step names it.

## Before the first attempt

Three questions to answer before touching the target. None of them has a fixed answer — they are
things to establish from evidence, because the answer differs per title and per machine.

### What has already worked here?

`get_saved_injection_profile(<exe path or name>)` returns whatever a previous session proved for
this title: the route, the start line, the elevation, and the routes the title is known to refuse.
If it returns something, run the recorded method first, unchanged. If it returns nothing, this is a
first attempt and everything below has to be discovered.

### Does the title validate the modules it loads?

Applications that validate their own modules commonly inspect what a process loads: file names,
directory paths, and sometimes exported symbol names. A module whose path or file name carries
an unexpected vendor string will not match what the application expects, and it usually responds
by exiting early with a short generic message that reads like an ordinary startup bug.

Whether this matters is a property of the application, not something to assume. Establish it:

- try the ordinary route first if the profile is empty,
- if the title exits within seconds and the only unusual thing about the process is which module
  was loaded, treat naming as the suspect,
- confirm by checking what the loaded module was called and where it lived.

If naming is the problem, the fix is to load the capture module from a path and file name that
carry no brand string. Both module-load entry points accept an explicit path
(`custom_dll` for `launch_and_inject_target`, `capture_dll` for `install_proxy_injection`), so
copy the module somewhere neutral and point at the copy. Choose the location from what the
machine offers: the title's own directory, the working directory for this turn, or any path that
is already free of brand strings. Do not assume a particular pre-made folder exists — verify with
a directory listing before relying on it.

The bytes inside the module cannot be renamed. Most validation checks names and paths, not
file contents; if a title checks contents, no rename will help and the route has to change instead
(see `connection-routes.md`).

### Which evidence answers "why did it exit"?

A title that dies in seconds has already told you why, somewhere. Before changing any parameter,
read what it wrote:

- the title's own log directory (often beside the log the launcher writes),
- the launcher's log directory under the user's local application data,
- the Windows application event log for the crash bucket and faulting module,
- a dialog the title raises: its caption and text are readable without activating the window.

Reading that evidence costs one command. Trying launch flags one at a time costs minutes each and
usually ends at the same answer. Two identical failures with different flags mean the flags are
not the variable — go back to the evidence.

## Goal

The task ends when a capture connection exists, not when an attempt fails. Everything between
the operator's request and that connection is evidence to act on.

Load this Skill whenever the user asks to connect, attach, load a capture module or "start and capture"
a program, and whenever a connection attempt produced an error the previous step did not explain.

## Scope

You own the whole path from "the program is not running" to "a live capture session exists".
That includes finding the real start command, choosing the connection route, and retrying on a
different route when one is refused. You do not deliver a Shader or a replay replacement here;
hand that to the Shader workbench Skill once the connection is live.

## Reference files

Read only the one the current step needs.

| File | Read it when |
|---|---|
| `references/environment-blockers.md` | the title exits within seconds, or vanishes after its window appears |
| `references/launcher-dispatch.md` | the title is not running yet, or starts and exits |
| `references/connection-routes.md` | a connection attempt was refused or produced no session |
| `references/symptom-triage.md` | an attempt returned something you did not expect |
| `references/persistence-rules.md` | you are about to retry, or about to report a step blocked |

## Order

1. Ask the Host what already works for this title: `get_saved_injection_profile(<exe or name>)`. A
   hit means run the recorded method first, unchanged — it encodes what a previous session proved,
   including the routes that title refuses. No record is not an error: continue, and record one
   with `save_injection_profile` once a route works.
2. Clear the environment blockers before choosing a route: a stopped the title's kernel-level service driver, and
   a launching shell whose job object would reclaim the title. See `references/environment-blockers.md`.
   These two cause most "it started and then died" reports.
3. Derive the start command from static evidence rather than from the launcher UI.
   See `references/launcher-dispatch.md`.
4. Record how the title actually started, then connect. See `references/connection-routes.md`.
5. When a route is refused, do not repeat it. See `references/symptom-triage.md` for what the
   response means, and `references/persistence-rules.md` for when you may stop.

## Operating rules

Local operations are yours to perform. Never hand work back to the operator: no "please click",
"please start it yourself", "confirm and I will continue". When a step needs a window, a click or
a keystroke, do it with `run_local_command` and a short PowerShell snippet. If no tool covers a
step, write the tool yourself, use it once, verify it, then reuse it while it stays valid.

Prefer routes that do not disturb the operator. The tiers below are ordered by how much they
interfere with whatever the operator is doing right now — not by how easy they are to write.

**Tier 1 — nothing visible to the operator.** Command lines, configuration files, protocol URIs,
registry values, deep links. Exhaust this tier before considering the next one. It costs the
operator nothing and produces a reusable command line.

**Tier 2 — the launcher is used as a last resort, but it is allowed.** Some launchers will only
start their title from a button press; the deep link merely switches pages and the executable
refuses a direct start. When tier 1 has genuinely been exhausted — every documented switch, the
protocol handler, the config and the registry — then driving the launcher is the correct next
step, not a forbidden one.

Preferred order inside tier 2, from least to most intrusive:

1. `InvokePattern` on the control through UI Automation. This does not move the physical cursor
   and usually works without raising the window; if it does raise it, that is acceptable.
2. `SendMessage`/`PostMessage` with the button's window handle.
3. Synthetic input (`SendInput`, cursor movement) — only if the first two are refused, and note in
   the reply that focus was taken.

Whatever works, the moment the title starts, capture how it was started (see
`launcher-dispatch.md`) so the next session can use tier 1.

**Tier 3 — ask the operator once.** If tier 2 cannot work — the launcher needs a human decision,
a login, or a captcha — say exactly which button to press and why, subscribe to process creation
first, and record the command line the launcher uses when they press it. One request for help that
ends with a stored command line is better than twenty minutes of guessing. Do not ask before tier 1
and tier 2 are actually done.

A tool that reports an interface is unavailable is a gap in the wrapper, not a limit of the
machine. Messages like "createElicitation is unavailable", "unsupported method", "schema mismatch"
mean the convenience layer does not expose that capability yet. Reproduce it yourself with
`run_local_command` before concluding anything is impossible: enumerate windows with EnumWindows
and read titles and classes; read a program's console by attaching to its pipes; query modules,
handles and services through Add-Type. Only after a self-written equivalent has actually run and
failed may you report the step as blocked, and the report must name what you tried.
