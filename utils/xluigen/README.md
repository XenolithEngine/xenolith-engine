# xluigen

The general HTML/CSS-to-renderer/ui compiler described by
[HTML codegen profile 1](../../docs/usage/ui/html-codegen.adoc).

`validate` checks the [manifest](schema/project.schema.json), HTML, applied CSS
capabilities, resources, typed fields, actions and navigation graph. `generate`
emits concrete C++ factories; the application builds real renderer/ui controls
and loads the retained CSS through StyleSystem. HTML parsing belongs to the host
compiler. Explicit annotations and review styles never enter product output.

```sh
xenolith-cli build /absolute/engine/utils/xluigen --engine /absolute/engine
# Substitute the host triple for other build hosts.
UIGEN=/absolute/engine/utils/xluigen/stappler-build/x86_64-unknown-linux-gnu/debug/cc/xluigen
"$UIGEN" validate /absolute/project/project.json --diagnostics json
"$UIGEN" generate /absolute/project/project.json --out /absolute/generated --depfile ui.d
"$UIGEN" check /absolute/project/project.json --out /absolute/generated --depfile ui.d
```

Exit codes: 0 success/current, 1 invalid project, 2 stale output (`check`),
64 usage, 74 I/O failure. JSON diagnostics form one array on stderr. `check`
writes nothing, including on an absent output directory. `preview` exports the
canonical browser runtime; NavigationHost executes the same operations in C++.

Generation owns `<unit>.gen.h`, `.gen.cpp`, `.resources.json`, `.sources.json`,
`.outputs.json`, `<unit>.assets/` and the optional depfile. A depfile is a plain
filename ending in `.d`, relative to `--out`; units sharing an output directory
must use different depfile names. Source maps contain relative paths, spans and
non-product metadata, without field values. The semantic hash excludes review,
source positions, output paths and timestamps; binary assets retain every byte.
Unchanged artifacts retain their timestamps. Removed owned files are removed,
unrelated files are preserved. Output symlinks and ownership overlaps are refused.

Writers acquire persistent `.xluigen.lock` and `.<unit>.lock` files. A journalled
`.<unit>.transaction/` stages replacements and backups, publishes the output list
last, and rolls back an interrupted replacement before the next generation.
`check` reports an unfinished transaction as stale. This provides recovery from
process interruption; it does not promise filesystem durability after power loss.

The [public compiler API](../../xenolith/tools/uigen/XLUiCodegen.h) accepts a
`SourceProvider`: filesystem input or application/editor buffers. `validate`
returns an owning `ValidationResult`; `generate` returns a `GenerationResult`
with artifacts in memory, reading the same source snapshot it validated. No
renderer, window or GPU dependency is needed by the host compiler.

## Build integration

Build the host compiler first. In a project Makefile, before `universal.mk`:

```make
LOCAL_UI_PROJECT := path/from/LOCAL_ROOT/project.json
LOCAL_UI_UNIT := app
# Optional absolute path to the host executable:
# LOCAL_UIGEN := /absolute/path/xluigen
include $(STAPPLER_BUILD_ROOT)/universal.mk
```

`LOCAL_UI_PROJECT` also accepts an absolute path. The helper adds renderer/ui,
generated C++/include paths and embedded assets. Output is `$(LOCAL_OUTDIR)/uigen`.
Its depfile uses `$(XLUIGEN_SOURCE)` and `$(XLUIGEN_OUT)`, tracks product HTML/CSS,
images, fonts and the manifest, and excludes review files. A missing generated
header/source, asset or manifest triggers regeneration. Bundle embedding waits for generation,
including on a clean parallel build. The generated unit must match the manifest.

## Application API

Include `<unit>.gen.h` and call
`ui::generated::<namespace>::<unit>().build(pageId, context)`. `BuildContext`
provides optional custom widget factories, a resource resolver (embedded files by
default), a font builder/controller and diagnostic handler. A missing required
resource, font builder or factory refuses construction. Add `view->getDocument()`
to the scene and call `view->apply(extent, density)` when the viewport changes.
Register font faces through `FontController::extend` while building a view with fonts.

`View::find<T>(id)` and `findBinding<T>(name)` return checked typed controls;
`ref(id)` includes the view generation and cannot resolve in a different instance.
`getEvents()` exposes declarations; Project construction binds native callbacks.
The optional action callback returns true for a handled event.
Retain the View for as long as its source stylesheet is needed. Disposal removes
its systems and logical source pointers, including if physical widgets outlive it.

Source CSS uses a separate HTML identity/ancestry graph, including inline ranges,
options and the head sibling slot. Widget types retain their normal appliers;
internal parts do not match authored universal/box selectors. Drawing order can
change without changing source sibling selectors. Default siblings share paint
priority zero and are ranked in source order; positive/negative explicit orders
sort above/below them within the parent. Browser review normalizes the fixture
stacking contexts and maps these native orders to z-index. This mode is opt-in; manually
constructed UI keeps its existing styling behavior.

## Checks and comparisons

Build `tests/uigen`, `tests/uigen/render`, `tests/uigen/controls` and `tests/window`
through the CLI, then run:

```sh
python3 tests/run-checks.py fast --only uigen --keep-stale
python3 tests/window/uigen-render-check.py --out /absolute/comparison
node tests/uigen/compare-browser.cjs /absolute/comparison
```

The [minimal fixture](fixtures/minimal/README.md) has two pages and one overlay;
the [controls corpus](fixtures/controls/README.md) covers all built-in control
kinds and source styling. Both use the same bundled face in Chromium and native
rendering at 1024×600 and 1280×720, density 1. Browser comparison needs Chromium
and Node; image diffs additionally need Pillow. Screenshots and box differences
are saved under `--out`. Native control chrome and font AA are compared separately
from the one-unit source-box tolerance. The paired corpus uses a calibrated
mean absolute channel difference ceiling of 5/255; glyph presence, image pixels
and source-box checks are independent of that aggregate threshold.

Build the minimal window variant with `XL_UIGEN_FIXTURE=minimal` in the CLI
build environment. Its binary is under `tests/window/stappler-build-minimal`:

```sh
python3 tests/window/uigen-render-check.py /absolute/minimal/testapp --minimal --out /absolute/comparison
node tests/uigen/compare-browser.cjs /absolute/comparison --minimal
```

The optional `tests/uigen/incremental-check.py` drives serial CLI rebuilds of the
controls harness; run it separately from other builds of that harness.

For navigation, construct `ui::generated::NavigationHost` with the Project and
BuildContext inside `FontController::extend`, then install it as scene content.
The host copies factories/callbacks, retains the controller and drops the temporary
font builder. Use `request({"push", "form", {}})` and the other declared operations;
transitions run after input dispatch. Keep Project descriptors alive (generated
projects are static). Resolve action sources through `host->resolve(event.source)`;
return false for an unhandled action. Call `shutdown()` when the embedding scene
stops if other owners may retain the host.

```sh
xluigen preview utils/xluigen/fixtures/navigation-project.json --out /absolute/preview
python3 -m http.server --directory /absolute/preview 8000
# Open http://localhost:8000/index.html; direct entry: ?page=form
```

Build `tests/uigen/navigation` and the window navigation variant
(`XL_UIGEN_FIXTURE=navigation`, output `stappler-build-navigation`), then run:

```sh
python3 tests/window/uigen-navigation-check.py --out /absolute/preview
node tests/uigen/navigation-browser.cjs /absolute/preview
python3 tests/window/uigen-navigation-check.py --width 1280 --height 720 --out /absolute/preview
node tests/uigen/navigation-browser.cjs /absolute/preview 1280 720
```

The drivers execute the shared navigation scenarios and save traces without field
values. When a native trace is present the browser driver compares it, excluding
opaque generation numbers. The C++ console, preview publication and native navigation
checks are registered in `tests/run-checks.py`; Chromium comparison is an explicit
check requiring Chromium and Node. All scripts need the fixture fonts to load before
input. The inspector's `uigen.page` remains an individual-page fixture switch for
rendering checks; navigation uses the dedicated stand.

`tests/uigen/tau` compiles the generated controls and renderer/ui as a static
archive for Tau (`--target x86_64-tau-none-elf+dll` or
`aarch64-tau-none-elf+dll`) with `__SPRT_USE_STL=0`. This is compile coverage,
without linking a Tau application or running hardware.

Sources: [navigation corpus](fixtures/navigation/README.md), [profile and references](../../docs/usage/ui/html-codegen.adoc#sources),
[compiler checks](../../tests/uigen/main.cpp),
[artifact/recovery checks](../../tests/uigen/generate-check.py),
[native rendering](../../tests/window/uigen-render-check.py),
[browser comparison](../../tests/uigen/compare-browser.cjs).
