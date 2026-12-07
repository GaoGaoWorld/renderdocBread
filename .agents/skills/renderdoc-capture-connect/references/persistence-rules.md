# Persistence rules

## The endpoint is a live connection

The task runs from the operator's request until a capture connection actually exists. Every error
along the way is information to use, not a reason to stop:

- a path reported as outside the working directory: switch to the command tool, which has no such
  boundary
- a process that exits within seconds: it needed the launcher's own arguments, so read the real
  command line the launcher used instead of guessing flags
- the module load reported successful but no connection appears: it landed in a process that
  does not own the graphics device, or it was unloaded before the device was created
- a permission refusal: change the elevation or the loading route
- a timeout: the target is still starting, so poll on an interval instead of resending

## Name the hypothesis before acting

Before each command, state in one line what you believe and what the next call will prove. A
result either confirms it or refutes it; either way the next step follows from that answer.

## Do not repeat a spent route

Two identical responses mean the route is exhausted. Record the conclusion, pick a different route
from `connection-routes.md`, and keep moving. Guard against loops by tracking which routes are
spent, not by retrying them.

Keep that ledger in the conversation as you go: route, response, conclusion. It is what you consult
before choosing the next move, and what the final report is built from.

## When you may report the step blocked

Only after every route in `connection-routes.md` has actually run and no connection exists. The
report must name each route and the response it produced. "It did not work" is not a report;
"handle load refused at high integrity, proxy install returned no session, Vulkan layer not
registered because the title renders through D3D12" is.

## Change tools, not authority

When a tool cannot reach something, change tools rather than permission: the command tool reaches
installed programs, registry keys and launcher configuration that the file tools cannot. Escalating
inside a tool that is structurally unable to do the job wastes the attempt.
