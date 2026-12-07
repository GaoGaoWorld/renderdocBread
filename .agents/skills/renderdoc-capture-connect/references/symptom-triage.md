# Symptom triage

Each symptom below has one meaning. Do not repeat a call whose symptom you already have: the
answer will not change.

| Symptom | Meaning | Next move |
|---|---|---|
| the title exits within a few seconds of starting | either the start path lacks the launcher's arguments, or the title's the title's own startup service/driver is stopped | check `environment-blockers.md` first — service and driver state takes one command and rules out half the causes; then look at the start line |
| the title shows a window and then disappears with no crash log | it was started from a shell and its job object reclaimed it | start it detached (`environment-blockers.md`), not with `Start-Process` from your own command |
| a path is reported as outside the working directory | the file tool is confined to the turn workspace, not that the path is wrong | switch to `run_local_command`, which has no such boundary |
| the handle request is refused | ordinary integrity cannot obtain it | elevate once with `run_local_command(elevated=True)`; if still refused, move to a load-time route |
| the loader call reports success but the module is absent afterwards | the program validates loaded modules and unloaded an unrecognised one | stop repeating the call; move to a load-time route |
| the module stays but no capture connection appears | it loaded and never reached initialisation, or landed in a process that does not own the device | confirm the program created a graphics device first, and that the module exports the entry point for this API (D3D11, D3D12 or Vulkan) |
| the program exists but connecting times out | it is inside its startup checks | wait ten seconds and probe once, not in a loop |
| no error and no effect | you connected to the wrong program | the one holding the graphics device is the one with the window; compare the launcher, the title and any crash handler |
| the tool reports an interface as unavailable | a gap in the wrapper, not a limit of the machine | reproduce the capability with `run_local_command` before concluding anything |
| output is empty | the command has not printed yet, or its output went to another stream | use `start_local_command` and `poll_local_command`; a growing `elapsed_seconds` with no output means the command itself is wrong |

## Reading a refusal correctly

A refusal is a statement about the route. It is not a statement about the request. Two routes
refused is not evidence that no route works; it is evidence about those two routes.

When a route is refused, write one line naming the route and its response, then choose the next
route. That record is what makes the final report meaningful, and it is what stops the same route
being tried a third time.
