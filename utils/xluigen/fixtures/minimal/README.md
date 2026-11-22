# Minimal profile-1 contract fixture

Open [home.html](home.html) directly in a browser. Follow its ordinary links to
[form.html](form.html) and [confirm.html](confirm.html). This profile-1 fixture
contains exactly two ordinary pages, one real editable field and one overlay.
Direct HTML links give standalone page fallbacks; Back/Home and mounting semantics
are specified by data attributes and [expected.json](expected.json), not executed
by the stage-2 rendering fixture. Apply is also a declarative action.

[project.json](project.json) follows the [manifest schema](../../schema/project.schema.json)
and [profile contract](../../../../docs/usage/ui/html-codegen.adoc).
The product stylesheet stays inside the engine's supported subset. Review CSS
removes browser UA control borders and excludes independent author notes from comparison. The note
sentinel and review.svg are excluded from product generation/dependencies.

Check at 1024×600 and 1280×720, density 1. Browser and native rendering use
`RobotoFlex.ttf` under the project family `FixtureSans`. The face is extracted
unchanged from the engine font sources and shared with the control corpus; see
[font licence](FONT-LICENSE.txt). Run the paired checks from [xluigen](../../README.md).
Each page/overlay is built in isolation; mounting and history belong to stage 3.

Expected cases cover every navigation operation, modal mount isolation, retained
field drafts, late instance events, repeat tap coalescing and action dispatch.
`expected.json` is normative test data for subsequent compiler/runtime checks,
not the implementation of those operations. The stage-1 frontend validates the
source graph and excludes the note and review resource.

Sources: [profile and references](../../../../docs/usage/ui/html-codegen.adoc#sources),
[Roboto Flex licence](https://raw.githubusercontent.com/googlefonts/roboto-flex/main/OFL.txt).
