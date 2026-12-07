# Connection routes

The route is chosen by what the target does with an unrecognised module, not by what is easiest
to call. Work down this list; each route answers a refusal the previous one hit.

## Handle-based first

`inject_into_process` is the ordinary route: it opens the target, loads the module and starts its
entry point. Use it when the target does not validate what it loads.

If it reports success but no session appears, do not call it again. The result will be identical.
Read `symptom-triage.md` and move to a load-time route.

## Later attach points

When a handle-based connection is refused, the route is wrong, not the effort. Try these in
order, and never return to a route that already produced a validation response.

**a) `install_proxy_injection` — highest success on applications that validate their modules**

The program loads a graphics proxy from its own directory. No handle into the program is needed
and validation sees it loading its own DLL name. This belongs immediately after the first
handle-based failure, not after a dozen other attempts.

**b) `register_vulkan_layer`**

The Vulkan loader brings the layer in through the graphics stack. Title validation polices
external threads far more strictly than it polices loader layers. Use it when the title renders
through Vulkan.

**c) Paused start**

Build a small launcher with `run_local_command` that creates the title paused, connects before
its worker threads exist, then resumes the main thread. Feed it the exact command line recorded
from the launcher so the start still satisfies the session check.

**d) Attach after the device exists**

Wait for the main menu and a live graphics device, then connect once. A window that already
reports a device is the cheapest target. Do not poll in a tight loop: probe once every ten
seconds.

## Choosing elevation

Start at the integrity the operator is running at. If the handle request is refused, elevate once
with `run_local_command(elevated=True)`. If it is still refused at high integrity the program
protects its own handle, and no further elevation will change that: move to a load-time route
instead of escalating again.

## Confirming the connection

A capture connection exists when a live frame capture succeeds, not when a loader call returned
zero. After any route reports success, request **one** live frame; that single call is the proof.

One frame is enough. Captured frames are hundreds of megabytes each and they land in the
operator's capture directory, so a second or third capture per verification is a defect, not
thoroughness. If the first frame comes back, the connection is proven — stop capturing and report.
Only capture again later if the operator asks for a specific event.

A proxy install, a Vulkan layer registration and a paused start all end with the module merely
*waiting*: the log line reads "Listening for target control on <port>". That is not a connection.
The session is only real once the Host has attached and can hand back a frame. When you see a
listening endpoint and no session:

1. confirm the program owns a graphics device (a visible window is the cheapest signal),
2. call `discover_and_attach_targets` or `request_live_frame_capture` yourself,
3. if the frame comes back, the connection is real; if not, the module is in the wrong process and
   you are back in `symptom-triage.md`.

Never finish the turn on "the module is loaded" or "the port is listening". The operator asked
for a working capture window, so the turn ends when a frame has been captured or a route has been
proven impossible.

## Hand the session to the operator

A listening port is not something the operator can use. Once a frame has been captured, attach the
session so it appears in Bread's remote host list as connected, not merely reachable:

```
discover_and_attach_targets      then verify with get_live_capture_status
```

The operator's next action is clicking that entry to open the capture. Leaving the target listed as
running-but-unattached means the work is invisible to them even though every check passed. Confirm
the status reports an attached session before you answer, and say in the reply which title is
attached so they know where to click.

## Record the result

Call `save_injection_profile(outcome='succeeded', ...)` the moment a frame comes back — not at the
end of the conversation, and not by hand-writing a file of your own. The Host owns the store and is
the only writer whose record the next session reads, so an unrecorded success costs the operator
the entire investigation again.

Fill in what the next attempt actually needs:

```
exe_path        the title executable you connected to
action          the route that worked (install_proxy_injection / start_process_watcher / ...)
inject_method   the primitive that worked (proxy / auto / thread_hijack / ...)
capture point_mode       the capture point timing that worked, if any
launcher_path   the launcher that supplied the session ticket, if one was used
launcher_args   the arguments that mattered
cmd_line        the exact start line that held
requires_admin  whether the successful route needed elevation
detected_apis   the graphics API the title presented through
notes           in one sentence: what held, and what must not be tried again
```

`notes` is the highest-value field. "Handle-based OpenProcess refused with error 5 under
startup validation; proxy route only" saves a future session from repeating four failed attempts.

After writing, read it back with `get_saved_injection_profile(<exe>)` and confirm the record is
there. An unverified save is the same as no save.

The same call with `outcome='failed'` is worth making when a route is refused for a reason that
will not change — it stops the next session from trying it.

## Verify the capture before reporting success

A connected session is not a delivered capture. A file can be perfectly valid — correct magic,
right driver, a thumbnail of the game — and still contain almost nothing, because the module
capture pointed a point that never reached the real renderer. File size alone does not decide this: a
16 MB capture of a menu looks identical to a 16 MB capture of a broken capture point.

Inspect the contents, not the size.

```
inspect_capture_content()
```

That one call returns the draw and dispatch totals, the resource inventory broken out by kind,
whether events carry names, and samples of both. Read the numbers against what this title should
produce and decide for yourself — there is no threshold that fits every game, scene or question.
A menu is legitimately light; a gameplay frame is not. Use a known-good capture of any other title
as the comparison point when you are unsure.

`get_frame_summary`, `get_resources` and `get_draw_calls` stay available when you need a specific
slice rather than the summary.

A capture with a handful of draw calls, no textures and no shaders is not a small capture — it is a
capture of the wrong thing.

### When the contents are empty

Two causes, and they need different fixes.

**The module loaded after the device was created.** The module is present but never saw the device
creation call, so it has no device to record through. Fix the timing, not the route: connect before
the device exists — a paused start, a proxy loaded at process start, or a layer registered ahead of
the loader.

**The module loaded into the wrong process.** Launchers and titles commonly split into a shell that owns
the window and a renderer that owns the device, and storefront clients add another layer. Connecting
to the shell produces a real session with events and no draw calls. Fix the target: find the process
that owns the graphics device before connecting.

Distinguish them by what the capture does contain. A device with zero draw calls means the capture point
attached to something that never rendered; an event list that starts mid-frame means the capture point
attached late.

### Iterate until it is real

Do not report success on a capture you have not inspected. If the contents are thin, say which of
the two causes the evidence points to, change that one thing, and capture again. Repeating the same
route with the same timing produces the same empty file.

The operator's question is never "did a file appear" — it is "can I open this and see the frame".
Answer that one.
