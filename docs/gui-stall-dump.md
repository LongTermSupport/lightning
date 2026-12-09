# GUI stall dump (Plan 00268 Task 2.6)

A runaway on the user's machine ends in the kernel's OOM kill with nothing logged about what the GUI thread was doing.
`stalltrace` (`src/app/GuiStallTracer`) already notices a stall, but only reports it after it ends, and a runaway does not
end. This adds an in-flight report, off by default.

## Switch

`LIGHTNING_GUI_STALL_DUMP=<seconds>` (integer, at least 1). Unset or `0`: nothing is created, no thread, no timer.
It starts the existing heartbeat and watchdog thread if `LIGHTNING_GUI_STALL_TRACE` is not already doing so.
`LIGHTNING_GUI_STALL_DUMP_RSS_MB=<n>` (default 1024) sets the second trigger.

The launcher for diagnostics teams sets `LIGHTNING_GUI_STALL_DUMP=6` with `LIGHTNING_GUI_STALL_TRACE=1000`. Six seconds is a
judgement, not a measured figure: the largest healthy stall on record for this app is 1062 ms (`docs/timeline-scrolling.md`),
the next 428 ms (`docs/feature-contracts.md`), and the only multi-second freezes on record were defects
(`docs/round-history.md`, a synchronous log sink). It leaves about 5x headroom over the largest healthy figure and is below the
7 s of unresponsiveness seen before the 4 Dec kill. The trace setting records every stall over 1 s with its category, so the
next real log gives the distribution and the value can be tuned from data.

## Triggers (the watchdog thread, every 50 ms; memory sampled once a second)

1. The GUI thread has not beaten for N seconds.
2. Anonymous RSS (`RssAnon` in `/proc/self/status`) grew by more than the limit within the last minute. Covers a loop that
   returns to the event loop each pass.

At most 3 dumps per `install()` (the app installs once); one per stall; the memory trigger at most once a minute.

## What is written (stderr, category `lightning.guistall`)

- `STALL DUMP (<trigger>)`: seconds silent, the active `stalltrace::Scope` category, `RssAnon` and its growth in the last minute.
- The watchdog then calls `QJSEngine::setInterrupted(true)` on the watched engines (the one documented cross-thread engine
  call; it stores a flag) and releases it when beats resume, and always after 5 s, so JS is never left disabled. For the stall trigger the hook also queues the release on the engine's own thread, so the flag clears at that thread's first event-loop turn and not at the watchdog's next 50 ms poll (until then every JS evaluation aborts, which emptied the timeline and left bindings undefined). The memory trigger keeps its 1 s hold. For a
  diagnostic run, ending a runaway JS loop is a feature.
- For a stall, a second line says what the interrupt showed: `the GUI thread resumed N ms after the interrupt, so JavaScript was
  running` (N up to 250: the interpreter polls the flag at every instruction), `... so it ended on its own and was not
  JavaScript` (later), or `still stalled 5 s after the interrupt, so it is not JavaScript`.

## No JS stack, and why (checked against qtdeclarative 6.11 and by a probe run)

The interrupt does not raise a JS exception inside the running code. The interpreter polls the flag in its `CHECK_EXCEPTION`
macro and jumps straight to its unwind handler (`src/qml/jsruntime/qv4vme_moth.cpp`, the macro near line 334 and the
`handleUnwind` label near line 1451), so no error object and no stack exists at that moment. The only "Interrupted" error
objects are made afterwards, with no frames, in `QJSEngine::evaluate` and `QJSEngine::callAsFunction`
(`src/qml/jsapi/qjsengine.cpp`, lines 551 and 631). A probe run on the CI pool agreed: `component.errors()` empty,
`engine.hasError()` false, `evaluate()` returned `Error: Interrupted` with an empty `stack`, and nothing reached the
`QQmlEngine::warnings` signal or the message handler (run 47740284675).

Reading the stack would need `QV4::ExecutionEngine` private API called on the GUI thread before the unwind. Qt offers no hook
there, and reading it from the watchdog thread while the GUI thread runs is a data race, so this ships without a JS stack.

## What it cannot show

The dump says whether JavaScript was the stall (the resume line), how long, in which `stalltrace::Scope` category if the
running code carries one (about fifteen sections do, such as `row-reveal`, `timeline-reset`, `image-decode`,
`rust-poll-drain`; `unattributed` otherwise), and how fast anonymous memory grew. It does not name a JS function or a C++
function. A native backtrace needs a core or a debugger on the GUI thread, which this switch does not provide.

## Code

- `GuiStallTracer` (Qt::Core only, several test targets compile it): trigger logic in `watchdogLoop`, a registry of interrupt
  hooks under the watchdog's mutex (also held while they run, so what a hook points at cannot be destroyed mid-call),
  `dumpEnabled()`, `dumpCount()`, `running()`, `interrupting()`, `maxStallMs()`.
- `GuiStallDump` (needs Qt::Qml): `stalltrace::watchEngine(QJSEngine *)` registers a hook that calls `setInterrupted`.
  `main.cpp` registers `QQmlApplicationEngine engine` and unregisters before it is destroyed. Public Qt API only.

## Tests (`tests/GuiStallDumpTest.cpp`, ctest `gui-stall-dump`)

1. Switch unset: `dumpEnabled()` false, no thread, no dump after a deliberate 1.5 s block.
2. A JS loop bounded at 8 s inside `Component.onCompleted`, switch at 1 s: the loop ends early, the dump line and figures are
   logged, the result line says JavaScript was running, and the engine evaluates afterwards.
3. A 1.8 s C++ sleep: the result line says it ended on its own and was not JavaScript; the engine survives.
4. A healthy loop with the switch on: no dump.
5. Memory growth over the limit: a dump.
