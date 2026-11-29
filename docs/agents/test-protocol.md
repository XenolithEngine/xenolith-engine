# The test protocol: what to run inside an iteration, and what before a commit

*What a change owes at each stage, what each stage costs (measured), which harnesses may run at once, and the
runner that decides all three.*

*Part of the [build & test guide](../../AGENTS.md). What each harness IS lives in
[the ready-made test projects](test-projects.md); building one, in [the quick reference](quick-reference.md).*

## The three tiers

```sh
tests/run-checks.py                  # FAST    - what the working tree's diff can break
tests/run-checks.py console          # CONSOLE - the six console harnesses, no window at all
tests/run-checks.py suite window     # every headless window check
tests/run-checks.py suite webserver  # embedded TCP lifecycle and real-client functional checks
tests/run-checks.py suite generated  # every committed generated file against its generator
tests/run-checks.py full             # THE GATE - every console harness and every window check
tests/run-checks.py --list           # the plan, without running it
```

| Tier | What it runs | Cost here | When |
|---|---|---|---|
| `console` | `runtimetest`, `libctest`, `localetest`, `uilayouttest`, `stapplertest`, `particlestest`, `vstoretest`, `flowtest` (reduced) | **14 s**, 6743 assertions | after any edit under `runtime/` or `stappler/` |
| `fast` (default) | `console`, plus the harnesses the changed directories owe, plus the window checks named after the changed files | 20 s – 2 min | after an edit, before the next one |
| `suite window` | every headless window check | 226 s at `-j4` (29 checks, before `particles-check`) | when the work is in `xenolith/renderer/ui` |
| `suite generated` | `xlkdl … --check` over every file `utils/xlkdl` writes: the runtime's ABI and API headers, basic3d's records | 12 s | a `fast` run picks the ones a change to a description, a generated file or `utils/xlkdl` owes |
| `full` | everything above plus the generator checks, `gittest`, `thirdpartytest`, `remotetest`, `tesstest`'s two goldens, `vstoretest --full` and `flowtest --full` | 223 s at `-j4`, 124 s at `-j8` | **before a commit** |

**The gate is `full`.** A `fast` run selects by name and by directory, so a change that breaks a widget it is not
named after is invisible to it by construction.

## What it costs, measured

On a 16-core Linux host, debug builds, nothing else running (2026-09-13):

| | jobs | assertions | `-j1` | `-j4` | `-j8` |
|---|---|---|---|---|---|
| the console harnesses | 5 | 3253 | 16 s | **12 s** | 12 s |
| the window checks | 29 | 1631 | 761 s | 226 s | **136 s** |
| the whole gate (`full`) | 35 | 4926 | ~13 min | 223 s | **124 s** |

`runtimetest` is 12 s of the console tier and `stapplertest` 4 s; `libctest`, `localetest` and `uilayouttest` are
under a second each. The window suite's own tail is `slider-check` and `menu-check` at 66 s, then `inline-edit`
(61 s), `chip` (58 s) and `picker` (51 s) - and at the other end `scale9` (3 s), `clipboard` (4 s) and `panel` (4 s).

## What may run at once

**Every window check, and it is proved rather than assumed.** The suite was run at `-j1`, `-j4` and `-j8`, and the
whole gate three times more: green. Contention costs job time and not correctness - 761 s of work becomes 823 s at
`-j4` (+8 %) and 932 s at `-j8` (+22 %) - and unlike the studio's suite this one scales all the way to `-j8`, because
its longest script is 66 s rather than two minutes.

**One script did fail at `-j8`, twice out of two, and it was the script's own budget rather than contention as such.**
`menu-check.py` waited 200 x 0.05 s = 10 s for its `testapp` to bind its socket, and `geometry-check.py` 15 s, where
every other check here waits 30 s; under eight parallel harnesses a startup can take longer than ten seconds, and the
run died with `app did not come up` and nothing else wrong. Both wait 30 s now, and two gates at `-j8` were green
afterwards. **The rule this leaves: a check waits 600 x 0.05 s for its harness**, and a lower number is a script that
will fail on a busy machine and nowhere else.

Each script starts its own `testapp` on its own socket (`/tmp/xl-<name>.sock`, overridable through
`XENOLITH_INSPECTOR_SOCK`) and quits it at the end, so nothing is shared but the machine. What a script collides with
is itself: one runner at a time.

**One window check starts another binary.** `particles-check.py` drives `examples/window/particles` rather than
`testapp` (`WINDOW_BINARIES` in the runner, 42 s): the runner hands it the binary, skips it as *not built* when the
example is not, and treats its leftover process as a stale `testapp`.

**Stale `testapp`s are killed before every run and reported after it.** A script that dies between its start and its
`quit` leaves a headless binary alive for ever, and the next run then talks to whatever the socket is bound to.

## Three exceptions, and they are exceptions on purpose

- **`xcb-side-check.py` is not headless and cannot be in any tier.** It drives a real X11 session with XTEST and takes
  the keyboard focus, so it fails whenever another window holds it. Run it by hand after touching `XcbWindow`'s key
  handling or `getKeySideModifier`: `XL_TEST_DISPLAY=:1 tests/window/xcb-side-check.py`.
- **`xdnd-check.py` needs a live X server as well**, though it takes no focus: python-xlib plays the XDND source
  against the `drag-external` stand. Run it by hand after touching the XDND target in `XcbWindow` or the selection
  reads in `XcbSupportWindow`: `XL_TEST_DISPLAY=:1 tests/window/xdnd-check.py`.
- **`markdown-perf-check.py` measures rather than checks**, and as things stand it cannot run at all: it regenerates
  its corpus with a `gen-big-md.py` that is not in the repository. Times belong to
  [measuring a frame](measuring-frames.md) anyway - a release build and a quiet machine.

## How the selection works

The console harnesses go by directory, which is [the test-projects table](test-projects.md) as code (`OWES` in the
runner): `runtime/` owes `runtimetest` and `libctest`, `runtime/libc_impl` the same pair the other way round,
`stappler/tess` the two `tesstest` goldens, `stappler/vstore` `vstoretest` and `flowtest`, `stappler/flow` `flowtest`, `stappler/` `stapplertest`, `xenolith/font` `localetest`,
`xenolith/core` and `xenolith/backend/vk` `computetest`, `xenolith/backend/webgpu` `wgpucompute`, `xenolith/core` and `xenolith/remote` `remotetest`. `computetest` and
`wgpucompute` are not in the `console` tier because they need a GPU device; on a host without one they print SKIP
and count no checks, and the runner shows them green.

The window checks go **by name**, because this repository names each script after the widget it drives:
`XLUiSlider.cc` selects `slider-check.py`, `XLUiInlineEditor.cc` selects `inline-edit-check.py`,
`XL2dVkParticlePass.cc` selects `particles-check.py`. `examples/` is outside the plan, except an example a window check
drives (`EXAMPLE_CHECKS`: `examples/window/particles` selects `particles-check.py`, and
`examples/window/{dndtree,form,dock}` select `remote-example-check.py`). The file name is
split on camel case rather than searched as a string - a substring search answers `text-input-check` for
`XLContext.cc`, and a plan with four wrong scripts in it is one nobody reads. Files whose name can not lead to
their check are listed in `WINDOW_ALSO`: the wire of a remote frame (`XL2dCommandList`,
`XLCoreFrameRequestProxy`, `XLClientAppThread`) selects `remote-cache-check.py` and its neighbours.

It is a heuristic and the runner treats it as one: a `xenolith/` change that names no widget still gets the five-script
`WINDOW_SMOKE` (style, geometry, scale9, canvas, hotkey - 39 s, ~250 assertions, and between them they touch layout,
the stylesheet, hit-testing, the canvas and the hotkey registry), and a path that matches nothing at all widens the
plan to everything and says so.

## What the protocol does not cover

- **Other targets.** Windows, Android, macOS and wasm are verified by BUILDING for them, and `tests/com`, `tests/wwin`,
  `tests/wthread`, `tests/mtl`, `tests/auxui`, `tests/wasm` are their harnesses:
  [verifying on the right target](cross-target.md).
- **`tests/headless`** needs a GLES build (`GLES=1`) and is driven by its own `gles-clear-check.py`.
- **Times.** [Measuring a frame](measuring-frames.md): a release build, a quiet machine, and no polling for frames.

## The studio, in the same shape

`xenolith-studio` carries the same tool and the same tiers (`tests/run-checks.py` there: `fast`, `suite <stand>`,
`console`, `full`) with its own measured table in its `docs/agents/test-protocol.md`. A change that spans both
repositories owes the gate on both, and the engine's first.

## Generated UI navigation

Build `tests/uigen/navigation` and `utils/xluigen` through xenolith-cli. The console
navigation/event and preview publication jobs run in `console`/`full`. The native
`uigen-navigation-check.py` requires the window binary built with
`XL_UIGEN_FIXTURE=navigation` (`stappler-build-navigation`); the runner reports it
missing when that variant has not been built. This fixture is independent of the
default rendering/control stand. Run the Chromium scenario comparison separately
at both extents as documented in [xluigen](../../utils/xluigen/README.md).

## Embedded webserver

Build `tests/webserver/unit` and `tests/webserver/host` through xenolith-cli first.
`webservertest` participates in the console tier; `suite webserver` runs it together
with `tests/webserver/functional.py`. Changes under `stappler/webserver` or
`tests/webserver` select both jobs in fast. Both are included in full. Their own
missing binaries are errors, rather than skips. See
[the webserver test guide](../../tests/webserver/README.adoc) for the host protocol
and the Linux/macOS build targets.
