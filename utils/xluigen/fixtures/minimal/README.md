# Minimal profile-1 contract fixture

Open [home.html](home.html) directly in a browser. Follow its ordinary links to
[form.html](form.html) and [confirm.html](confirm.html). This profile-1 fixture
contains exactly two ordinary pages, one real editable field and one overlay.
Direct HTML links give standalone page fallbacks; Back/Home and mounting semantics
are specified by data attributes and [expected.json](expected.json). Apply is a
declarative action. The canonical preview and NavigationHost execute these declarations;
the individual-page rendering stand remains available for geometry comparison.

[project.json](project.json) follows the [manifest schema](../../schema/project.schema.json)
and [profile contract](../../../../docs/usage/ui/html-codegen.adoc).
The product stylesheet stays inside the engine's supported subset. Review CSS
removes browser UA control borders and excludes independent author notes from comparison. The note
sentinel and review.svg are excluded from product generation/dependencies.

Check at 1024×600 and 1280×720, density 1. Browser and native rendering use
`RobotoFlex.ttf` under the project family `FixtureSans`. The face is extracted
unchanged from the engine font sources and shared with the control corpus; see
[font licence](FONT-LICENSE.txt). Run the paired checks from [xluigen](../../README.md).
The [navigation corpus](../navigation/README.md) reuses these documents for shared
browser/native mounting, history, input and action checks.

Expected cases cover every navigation operation, modal mount isolation, retained
field drafts, late instance events, repeat tap coalescing and action dispatch.
`expected.json` is normative test data for subsequent compiler/runtime checks,
not the implementation of those operations. The stage-1 frontend validates the
source graph and excludes the note and review resource.

Sources: [profile and references](../../../../docs/usage/ui/html-codegen.adoc#sources),
[Roboto Flex licence](https://raw.githubusercontent.com/googlefonts/roboto-flex/main/OFL.txt).
