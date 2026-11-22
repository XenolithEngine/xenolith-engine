/**
 Copyright (c) 2026 Stappler Team <admin@stappler.org>

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
 **/

#include "XLCommon.h"

#include "app/TestRegistry.h"

#include "layout/AutoMarginLayout.h"
#include "css/NthChildLayout.h"
#include "css/CssVarLayout.h"
#include "css/CalcLayout.h"
#include "widgets/ButtonLayout.h"
#include "css/CombinatorLayout.h"
#include "dock/AccordionLayout.h"
#include "dock/DockLayoutLayout.h"
#include "dock/DockSplitterLayout.h"
#include "dock/DockTabsLayout.h"
#include "dock/DockFocusLayout.h"
#include "dock/DockPersistLayout.h"
#include "render/DamageLayout.h"
#include "render/FrameCaptureLayout.h"
#include "render/GradientLayout.h"
#include "render/ResourceUploadLayout.h"
#include "render/LabelFillLayout.h"
#include "render/FontPersistentLayout.h"
#include "layout/FitContentLayout.h"
#include "layout/FlexboxLayout.h"
#include "layout/TableLayout.h"
#include "app/GeneralLayout.h"
#include "css/HoverLayout.h"
#include "layout/CssFlowLayout.h"
#include "layout/OverflowLayout.h"
#include "css/InheritedStyleLayout.h"
#include "layout/LabelUpdateLayout.h"
#include "layout/MeasureProtocolLayout.h"
#include "window/MultiWindowLayout.h"
#include "window/GeometryLayout.h"
#include "window/QueueCacheLayout.h"
#include "window/FrameRequestLayout.h"
#include "widgets/NumberFieldLayout.h"
#include "widgets/VectorFieldLayout.h"
#include "widgets/ColorFieldLayout.h"
#include "widgets/ChipRowLayout.h"
#include "widgets/ClipboardLayout.h"
#include "widgets/TextViewLayout.h"
#include "widgets/PanelLayout.h"
#include "widgets/SelectLayout.h"
#include "widgets/SliderLayout.h"
#include "widgets/SearchPickerLayout.h"
#include "widgets/InlineEditorLayout.h"
#include "widgets/TableViewLayout.h"
#include "widgets/TextInputLayout.h"
#include "widgets/FormLayout.h"
#include "widgets/HotkeyLayout.h"
#include "widgets/MenuLayout.h"
#include "layout/ParentResizeLayout.h"
#include "css/PlatformLayout.h"
#include "template/PugCascadeLayout.h"
#include "template/PugLayout.h"
#include "template/GeneratedLayout.h"
#include "render/RenderLevelLayout.h"
#include "render/Scale9Layout.h"
#include "widgets/CanvasViewLayout.h"
#include "widgets/ScrollBarLayout.h"
#include "widgets/ContextMenuLayout.h"
#include "widgets/HitTestLayout.h"
#include "widgets/TooltipLayout.h"
#include "widgets/FloatingLayout.h"
#include "widgets/ScrollThrashLayout.h"
#include "widgets/SelectionLayout.h"
#include "widgets/SelectionNavLayout.h"
#include "widgets/ListSelectionLayout.h"
#include "widgets/MarqueeLayout.h"
#include "text/ShapingLayout.h"
#include "text/MarkdownLayout.h"
#include "css/SelectorLayout.h"
#include "css/SpecificityLayout.h"
#include "css/StateLayout.h"
#include "css/VisibilityLayout.h"
#include "css/WatchCssLayout.h"
#include "css/WatchCssRecursiveLayout.h"
#include "drag/DragBasicLayout.h"
#include "drag/DragActionsLayout.h"
#include "drag/DragPayloadLayout.h"
#include "drag/DragTextLayout.h"
#include "drag/DragExternalLayout.h"

#include <stdlib.h> // getenv

namespace STAPPLER_VERSIONIZED stappler::xenolith::app {

template <typename T>
static Rc<basic2d::SceneLayout2d> TestRegistry_make() {
	return Rc<T>::create();
}

// The registry is the source tree: one array of tests per directory under `src/`, tied together by
// the group list at the bottom, and a test is addressed the way its sources are - `css/nth`.
//
// Order matters twice, and both times it is the order written here: the menu shows a group's
// entries in it, and the environment scan walks the groups in the order they are declared, taking
// the first entry whose variable is set.

// src/css - CSS engine: selectors, cascade, live reload

// clang-format off
static const TestInfo s_cssTests[] = {
	TestInfo{StringView("combinator"), StringView("XL_COMBINATOR_TEST"), StringView("CSS combinators"),
		StringView("Descendant, child, adjacent and general sibling. Per row the left swatch must "
				   "take the rule's colour and the right one must stay grey."),
		TestRegistry_make<CombinatorLayout>},

	TestInfo{StringView("specificity"), StringView("XL_SPECIFICITY_TEST"), StringView("CSS specificity"),
		StringView("Every swatch matches several conflicting rules; the colour of the "
				   "highest-specificity one must win, source order only breaking ties."),
		TestRegistry_make<SpecificityLayout>},

	TestInfo{StringView("nth"), StringView("XL_NTH_TEST"), StringView("Structural pseudo-class selectors"),
		StringView("Rows of swatches coloured by :nth-child and friends; the last two rows are "
				   "mutated at runtime, so their colours must shift as items are inserted, "
				   "removed and re-ordered."),
		TestRegistry_make<NthChildLayout>},
 
	TestInfo{StringView("hover"), StringView("XL_HOVER_TEST"), StringView("Interactive pseudo-classes"),
		StringView("Fixed states first (grey, red, blue, green, purple), then one swatch that must "
				   "follow the pointer through :hover at runtime."),
		TestRegistry_make<HoverLayout>},

	TestInfo{StringView("selector"), StringView("XL_SELECTOR_TEST"),
		StringView("Functional pseudo-classes"),
		StringView("`:not()`, `:is()` and `:where()`, and what each one counts for. Matching is "
				   "half the claim and specificity is the other: `:where()` matches exactly like "
				   "`:is()` while counting for NOTHING, which is what a layered stylesheet needs "
				   "and what no screenshot can show - so the stand is mostly pairs of rules "
				   "written to conflict. The argument is one compound: a combinator, a nested "
				   "functional pseudo-class or a structural one is refused, and the rules around "
				   "the refusal must survive it. Drive it over the inspector: selector.state, "
				   "selector.set-class."),
		TestRegistry_make<SelectorLayout>, true},

	TestInfo{StringView("state"), StringView("XL_STATE_TEST"), StringView("Control states as CSS"),
		StringView("The states a control publishes to a stylesheet: :invalid/:valid, "
				   ":read-only/:read-write, :indeterminate, :required/:optional, :default, and the "
				   "two focus states :focus-visible/:focus-within. Every one of them is put there "
				   "by its REAL producer - the form rejecting an empty required field, an edit "
				   "lock, a read-only text input, a progress bar with no total, the submit button "
				   "becoming the form's default, the tab ring being walked - so what is checked is "
				   "that a widget's own state reaches a selector, not that the parser knows the "
				   "word. Drive it over the inspector: state.state, state.submit, state.set-lock, "
				   "state.set-readonly, state.set-progress, state.focus."),
		TestRegistry_make<StateLayout>, true},

	TestInfo{StringView("css-var"), StringView("XL_CSSVAR_TEST"), StringView("CSS custom properties and var()"),
		StringView("Boxes coloured and sized through variables, including a fallback, a nested "
				   "reference and a cycle that must be dropped; the last box repaints when a "
				   "class on its ancestor overrides the variable."),
		TestRegistry_make<CssVarLayout>},

	TestInfo{StringView("calc"), StringView("XL_CALC_TEST"), StringView("calc() and per-node custom properties"),
		StringView("Rows of boxes sized by arithmetic; the five after them use expressions that "
				   "cannot reduce to one unit and must fall back to 40px. The last rows take "
				   "their width from a property declared on the node itself - one widens and one "
				   "falls back to a default while the test runs."),
		TestRegistry_make<CalcLayout>},

	TestInfo{StringView("inherited"), StringView("XL_INHERITED_TEST"), StringView("Inherited CSS properties"),
		StringView("Labels with explicit small black text must render with the inherited style "
				   "instead - and revert once the rule is removed."),
		TestRegistry_make<InheritedStyleLayout>},

	TestInfo{StringView("visibility"), StringView("XL_VISIBILITY_TEST"), StringView("display:none / visibility:hidden"),
		StringView("Row 1 must collapse the hidden box, row 2 must keep its gap. Removing the "
				   "classes must restore both rows identically."),
		TestRegistry_make<VisibilityLayout>},

	TestInfo{StringView("platform"), StringView("XL_PLATFORM_TEST"), StringView("@media (platform: ...)"),
		StringView("The swatch takes the colour of the platform it runs on; the rules for every "
				   "other platform must be filtered out."),
		TestRegistry_make<PlatformLayout>},

	TestInfo{StringView("watch-css"), StringView("XL_WATCH_CSS_TEST"), StringView("CSS live reload"),
		StringView("The stylesheet file is rewritten while running: the swatch must turn from red "
				   "to green with no restart."),
		TestRegistry_make<WatchCssLayout>},

	TestInfo{StringView("watch-css-recursive"), StringView("XL_WATCH_CSS_RECURSIVE_TEST"), StringView("CSS live reload (descendant)"),
		StringView("Same rewrite, but the styled node is a child covered by one recursive "
				   "resolver: the inner square must turn green too."),
		TestRegistry_make<WatchCssRecursiveLayout>},
};

// src/layout - placement and measurement
static const TestInfo s_layoutTests[] = {
	TestInfo{StringView("flex"), StringView("XL_FLEX_TEST"), StringView("Flexbox / grid placement"),
		StringView("The same boxes placed by both LayoutSystem backends; the control bar cycles "
				   "the container parameters, Mode switches flex and grid."),
		TestRegistry_make<FlexboxLayout>},

	TestInfo{StringView("table"), StringView("XL_TABLE_TEST"),
		StringView("Table placement: shared columns, spans, collapsed borders"),
		StringView("Four rows over one column template, each row a node of its own. D spans two "
				   "columns, F spans two rows and row 3 skips the column it still owns. The "
				   "control bar cycles the template, table-layout and border-collapse."),
		TestRegistry_make<TableLayout>},

	TestInfo{StringView("css-flow"), StringView("XL_CSS_FLOW_TEST"), StringView("Size, flow and draw order of a flex item"),
		StringView("Row 1: min-width and max-width hold, the third box absorbs the rest. Row 2: the "
				   "black overlay must not shrink its siblings. Row 3: the pink box arrives a "
				   "second late and must still take the rest of the row. Row 4: placed "
				   "green-blue-red by `order`, drawn red-blue-green by `-xl-z-order`."),
		TestRegistry_make<CssFlowLayout>},

	TestInfo{StringView("overflow"), StringView("XL_OVERFLOW_TEST"),
		StringView("CSS overflow: clipping and scrolling"),
		StringView("Six boxes over the same content. `overflow-y: auto` keeps the items at their "
				   "declared height and scrolls; `visible` still crushes them; `hidden` clips an "
				   "oversized child; a box whose content fits keeps flex-grow working and reports "
				   "no range; and a single non-visible axis clips on that axis ALONE, leaving the "
				   "other one to flow. The last two are read by EYE: a surface-level ui::Panel "
				   "inside the clip must draw (red, "
				   "clipped), and two outside it must stack green under magenta - the draw-order "
				   "case a scissor exposes."),
		TestRegistry_make<OverflowLayout>},

	TestInfo{StringView("auto-margin"), StringView("XL_AUTO_MARGIN_TEST"), StringView("margin: auto on a flex item"),
		StringView("Row 1 pushes its last box to the right edge, row 2 centres its only box, rows 3 "
				   "and 4 centre one box vertically against align-items: flex-start and stretch."),
		TestRegistry_make<AutoMarginLayout>},

	TestInfo{StringView("fit-content"), StringView("XL_FITCONTENT_TEST"), StringView("fit-content sizing"),
		StringView("Boxes sized from their own content, including a nested fit-content container. "
				   "Changing a label's text must resize its ancestors."),
		TestRegistry_make<FitContentLayout>},

	TestInfo{StringView("measure"), StringView("XL_MEASURE_TEST"), StringView("Content measurement protocol"),
		StringView("Six boxes sized by six different routes: a custom measure system, the "
				   "MeasureComponent fallback, a Label, and one fixed box that must not be "
				   "measured at all."),
		TestRegistry_make<MeasureProtocolLayout>},

	TestInfo{StringView("label-update"), StringView("XL_LABEL_UPDATE_TEST"), StringView("Label text change after layout"),
		StringView("Three identical chains per group; the last one gets its text after the first "
				   "layout and then loses it again. Every box must match the chain built with that "
				   "text."),
		TestRegistry_make<LabelUpdateLayout>},

	TestInfo{StringView("parent-resize"), StringView("XL_PARENT_RESIZE_TEST"), StringView("Restyle on parent resize"),
		StringView("Percent metrics resolved against the parent: the nested boxes must keep their "
				   "proportions when the containers change size."),
		TestRegistry_make<ParentResizeLayout>},
};

// src/widgets - ui:: widgets and their styling; scroll virtualization
static const TestInfo s_widgetsTests[] = {
	TestInfo{StringView("button"), StringView("XL_BUTTON_TEST"), StringView("ui::Button styling"),
		StringView("Fill and outline drawn by the button type appliers, label styled by the same "
				   "recursive resolver. The lower button verifies per-corner radii."),
		TestRegistry_make<ButtonLayout>},

	TestInfo{StringView("panel"), StringView("XL_PANEL_TEST"), StringView("ui::Panel / Checkbox / Badge styling"),
		StringView("Panel, checkbox and badge take their fill and corners from CSS through their "
				   "own type appliers; the last box is a plain Layer under the same rule."),
		TestRegistry_make<PanelLayout>},

	TestInfo{StringView("text-input"), StringView("XL_TEXT_INPUT_TEST"), StringView("ui::TextInput"),
		StringView("Four fields: plain, password, read-only and one whose text overflows. Typing "
				   "must move the caret, selection must highlight, a long press must select the "
				   "word under the finger and then, held on, everything, the focused field must "
				   "take the accent outline from `text-input:focus`, and the long field must clip "
				   "at its border. Drive it over the inspector: text-input.focus, send_input "
				   "native=true, send_text."),
		TestRegistry_make<TextInputLayout>, true},

	TestInfo{StringView("form"), StringView("XL_FORM_TEST"), StringView("ui::FormSystem"),
		StringView("Two text fields, a checkbox, a transient field, one collapsed field and "
				   "submit/reset buttons. Tab must walk them in document order and wrap, Shift+Tab "
				   "must walk back, a collapsed or disabled field must drop out of the ring, Enter "
				   "must submit, and a missing or malformed required field must block the submit "
				   "and take the `.invalid` outline. Drive it over the inspector: form.state, "
				   "form.collect, send_input native=true."),
		TestRegistry_make<FormLayout>, true},

	TestInfo{StringView("hotkey"), StringView("XL_HOTKEY_TEST"), StringView("Global hotkeys"),
		StringView("Four subscribers on one combination: one that declines, one global, one "
				   "FocusedOnly inside a SingleFocus group and one inside an Exclusive group. The "
				   "focused subscriber must be offered the key first, a decline must fall through "
				   "to the next, the first to accept must stop the walk, and a combination nobody "
				   "handled must still reach an ordinary key recognizer. Drive it over the "
				   "inspector: hotkey.log, hotkey.list, hotkey.rebind, send_input native=true."),
		TestRegistry_make<HotkeyLayout>, true},

	TestInfo{StringView("menu"), StringView("XL_MENU_TEST"), StringView("ui::MenuSource / ui::MenuSystem"),
		StringView("One model shown twice: an inline menu and a popup. The leading icons and the "
				   "accelerators must line up in one column across every row, the long title must "
				   "wrap and make its row taller, the reported row height must equal the height "
				   "the row is drawn at, a hidden item must not occupy a row, the custom node must "
				   "be built exactly once, a KeepOpen toggle must not close the menu and a submenu "
				   "must open as a second surface that the root takes down with it. Drive it over "
				   "the inspector: menu.metrics, menu.state, menu.open, menu.activate."),
		TestRegistry_make<MenuLayout>, true},

	TestInfo{StringView("number"), StringView("XL_NUMBER_TEST"), StringView("ui::NumberField"),
		StringView("Four numeric fields: whole, real, one ranged 0..999 and one in a form. Typing a "
				   "fractional part into the whole field must be refused, and so must a number past "
				   "the declared range - the value stays put, no callback fires and the node takes "
				   "the `.invalid` outline - while DRAGGING an unfocused field past the end must "
				   "stop at it. Up and Down step by exactly one step, blur restores the text of a "
				   "refused edit, and parse(format(v)) must come back the same number. Drive it "
				   "over the inspector: number.state, number.set-text, number.roundtrip, "
				   "send_input native=true."),
		TestRegistry_make<NumberFieldLayout>, true},

	TestInfo{StringView("slider"), StringView("XL_SLIDER_TEST"), StringView("ui::Slider"),
		StringView("Five sliders: a whole-number scale, one with an exactly representable "
				   "fractional step, one whose declared maximum is NOT a whole number of steps "
				   "away, a vertical one and one inside a form. The widget carries a step INDEX "
				   "and not a fraction, so a drag and an arrow press that land on the same notch "
				   "must produce the same number rather than two close ones; the unreachable "
				   "maximum must be reported and not trimmed; a horizontal slider must ignore "
				   "Up/Down and a vertical one Left/Right; and the form must collect the VALUE. "
				   "Drive it over the inspector: slider.state, slider.metrics, slider.set-value, "
				   "slider.lock, send_input native=true."),
		TestRegistry_make<SliderLayout>, true},

	TestInfo{StringView("select"), StringView("XL_SELECT_TEST"), StringView("ui::Select"),
		StringView("Two drop-downs and a text field. The closed control must show the chosen "
				   "option's title and icon; opening it must produce a menu SURFACE whose rows are "
				   "the options, with the current one checked and highlighted. In the open list the "
				   "arrows must walk the rows and skip the disabled one, Enter must choose and "
				   "close, Escape must close and change nothing - and while it is open the field "
				   "beside it must not see a single arrow. Closed, Up/Down step the value in place. "
				   "The second control is a form field: what is collected is the option's id. Drive "
				   "it over the inspector: select.state, select.open, select.step, send_input "
				   "native=true."),
		TestRegistry_make<SelectLayout>, true},

	TestInfo{StringView("search-picker"), StringView("XL_SEARCH_PICKER_TEST"),
		StringView("ui::SearchPicker"),
		StringView("A query line over a virtualized result list, and the same surface behind a control "
				   "that opens a popup. Typing must narrow the list and order it by score; the "
				   "highlighted characters must be the ones the matcher named, in UTF-16 units - the row "
				   "led by two emoji is what tells the two index spaces apart. Up/Down must walk the "
				   "rows while the caret stays in the query line, Enter must choose and Escape must close "
				   "without choosing; the field beside the control must not see an arrow while the popup "
				   "is up. Drive it over the inspector: search-picker.state, search-picker.query, "
				   "search-picker.select, search-picker.mode, send_input native=true."),
		TestRegistry_make<SearchPickerLayout>, true},

	TestInfo{StringView("inline-edit"), StringView("XL_INLINE_EDIT_TEST"),
		StringView("ui::InlineEditor"),
		StringView("An editor placed OVER a rectangle instead of inside what it edits. Double-clicking "
				   "the label opens one; the table opens one over a cell. Rebuilding every row of the "
				   "table underneath an open editor must leave the typed text alone - that is the whole "
				   "point of the widget - while scrolling must END the edit and KEEP what was typed. "
				   "Escape must put the original back, a refused commit must leave the editor open, and "
				   "the field beside them must not see a key while an editor is up. Drive it over the "
				   "inspector: inline-edit.state, inline-edit.begin, inline-edit.rebuild, "
				   "inline-edit.scroll, send_input native=true."),
		TestRegistry_make<InlineEditorLayout>, true},

	TestInfo{StringView("table-reorder"), StringView("XL_TABLE_REORDER_TEST"),
		StringView("ui::TableView row geometry and reorder"),
		StringView("A table whose rows are dragged by a grip column and moved by Alt+Up / Alt+Down. "
				   "The grip is a column the CALLER declared, so the other columns keep their numbers. "
				   "Dragging and table.reorder must produce the same order; the insertion line must sit "
				   "on a row boundary and never inside a row; a refused move must change neither the "
				   "order nor the selection; and after a move the selection must follow the ROW, not the "
				   "index. Row geometry answers for rows scrolled out of view, which is what the drop "
				   "index is derived from. Drive it over the inspector: table.state, table.reorder, "
				   "table.row-rect, table.boundary-at, send_input native=true."),
		TestRegistry_make<TableViewLayout>, true},

	TestInfo{StringView("vector"), StringView("XL_VECTOR_TEST"), StringView("ui::VectorField"),
		StringView("Three rows of number fields that are one value each, and a text field after "
				   "them. What the form collects must be ONE array under one name; Tab must walk "
				   "the components and leave the row only at its ends, and Shift+Tab entering the "
				   "row must land on its LAST component. A number typed past the declared range "
				   "must mark the ROW, name the component in the message and leave the other "
				   "components alone, while dragging past the end must stop at it. Changing the "
				   "arity must keep the values that still have an index. Drive it over the "
				   "inspector: vector.state, vector.set-text, vector.set-arity, send_input "
				   "native=true."),
		TestRegistry_make<VectorFieldLayout>, true},

	TestInfo{StringView("color"), StringView("XL_COLOR_TEST"), StringView("ui::ColorField"),
		StringView("Three colour fields and a text field. Headless has no system colour dialog, so "
				   "`auto` must open the widget's OWN picker - a real surface with the palette in "
				   "it - while `system`, asked for explicitly, must fail with a reason instead of "
				   "opening nothing. The hex line must read whatever sprt::geom::readColor reads, "
				   "Enter must keep a refusal on screen and blur must put the value's own text "
				   "back, and the form must collect one hex string. Drive it over the inspector: "
				   "color.state, color.set-mode, color.open, send_input native=true."),
		TestRegistry_make<ColorFieldLayout>, true},

	TestInfo{StringView("chip"), StringView("XL_CHIP_TEST"), StringView("ui::Chip / ui::ChipRow"),
		StringView("Four rows of chips and a text field. A row is ONE form field: the form must "
				   "collect one ARRAY of ids in left-to-right order, and a Required row that is "
				   "empty must be refused once. Removing the middle chip must leave the order of "
				   "the rest alone; at the declared maximum the \"+\" must be dead and open "
				   "nothing, and with unique ids the options already in the row must come up "
				   "disabled IN THE MENU. Backspace with nothing selected must SELECT the last "
				   "chip rather than delete it. The narrow row must wrap, and the height it "
				   "reports must be the height it draws at. Drive it over the inspector: "
				   "chip.state, chip.set-width, chip.open, send_input native=true."),
		TestRegistry_make<ChipRowLayout>, true},

	TestInfo{StringView("clipboard"), StringView("XL_CLIPBOARD_TEST"),
		StringView("xenolith::ClipboardSession"),
		StringView("One payload with two representations, and a preference list that decides which "
				   "comes back. A list matching nothing must still be answered EXACTLY ONCE - "
				   "wayland answers an unoffered type with silence and the base controller answers "
				   "twice, which is what the seam exists to hide. A cancelled read must not be "
				   "answered at all, and neither must one whose field lost focus. What a "
				   "ui::TextInput copies a ui::TextView must paste, because copy/cut/paste live in "
				   "the base now; but a masked field must still refuse, and a text view must still "
				   "not mask. Drive it over the inspector: clipboard.write, clipboard.read, "
				   "clipboard.state."),
		TestRegistry_make<ClipboardLayout>, true},

	TestInfo{StringView("text-view"), StringView("XL_TEXT_VIEW_TEST"),
		StringView("ui::TextView undo history"),
		StringView("A multi-line view that answers Ctrl+Z and a plain field beside it that does "
				   "NOT - a field commits into somebody's document, and one that swallowed the "
				   "chord would undo the typing instead of the edit. A run of keystrokes must be "
				   "ONE entry until its idle window passes; a paste must be one of its own; undo "
				   "must put back the caret as well as the characters, and must not record itself. "
				   "Typing goes through the platform (native=true), because the processor owns "
				   "printable keys and a typed character reaches the widget only as an echo. Drive "
				   "it over the inspector: text-view.state, text-view.undo, text-view.redo, "
				   "text-view.history-break, send_input native=true."),
		TestRegistry_make<TextViewLayout>, true},

	TestInfo{StringView("scroll-thrash"), StringView("XL_SCROLL_THRASH_TEST"), StringView("Scroll virtualization runaway"),
		StringView("Rows that never match the size their item declared. The list must still scroll "
				   "and the run must end with 0 failures instead of stalling on a rebuild loop."),
		TestRegistry_make<ScrollThrashLayout>},

	TestInfo{StringView("context-menu"), StringView("XL_CONTEXT_MENU_TEST"),
		StringView("ui::ContextMenuTarget / ui::ContextMenuSystem"),
		StringView("Nested regions that answer a right click differently, and the two ways of "
				   "refusing one. A menu is declared by a target that publishes itself while it is "
				   "DRAWN, so the topmost wins and an invisible one does not exist; the point "
				   "reaches the builder in the target's own space; a target offering nothing "
				   "blocks the region under it rather than falling through; and a widget that "
				   "swallows the right button stops the menu without declaring anything. On touch "
				   "the same menu comes from a long press - and from a mouse held just as long, it "
				   "must not. Inspector: context-menu.state, context-menu.open-at, "
				   "context-menu.close, context-menu.reset."),
		TestRegistry_make<ContextMenuLayout>, true},

	TestInfo{StringView("hit-test"), StringView("XL_HIT_TEST_TEST"),
		StringView("The per-frame hit-test registry"),
		StringView("One registry answers \"what is under this point\" for drag targets, context "
				   "menus and tooltips alike, and a node publishes itself into it by being DRAWN. "
				   "So the topmost wins, an invisible node is simply absent, the part of a node "
				   "scrolled outside its scissor cannot be hit, and a square turned 45 degrees is "
				   "missed in the corners of its own bounding box - the box is only the fast "
				   "reject. The padding belongs to whoever asks, not to the record. Inspector: "
				   "hit-test.registry, hit-test.query, hit-test.rects."),
		TestRegistry_make<HitTestLayout>, true},

	TestInfo{StringView("tooltip"), StringView("XL_TOOLTIP_TEST"),
		StringView("ui::TooltipComponent hover hints"),
		StringView("A hint is data on a node, and ONE listener on the scene decides which node the "
				   "pointer rests on. So the hints here are declared in init(), before anything is "
				   "in a scene, and the coordinator appearing at all is a check; the topmost of two "
				   "overlapping nodes wins; a hover padding belongs to the node that declared it; a "
				   "disabled hint is invisible to the resolution; and a node slid out from under a "
				   "pointer that never moved loses the hint. Inspector: tooltip.state, "
				   "tooltip.set-delay, tooltip.set-text, tooltip.set-enabled, tooltip.remove, "
				   "tooltip.move, tooltip.measure."),
		TestRegistry_make<TooltipLayout>, true},

	TestInfo{StringView("floating"), StringView("XL_FLOATING_TEST"),
		StringView("ui::FloatingSystem in-scene windows"),
		StringView("A window inside the scene over a background that counts every pointer answer. "
				   "The header moves it and a press on a button there stays a press; eight borders "
				   "resize it; it stays within the scene. It is drawn above an opaque Panel, and "
				   "where it is drawn nothing below it is tapped, scrolled, hovered or hinted, while "
				   "its content is. Inspector: floating.state, floating.set-frame, floating.reset."),
		TestRegistry_make<FloatingLayout>, true},

	TestInfo{StringView("scrollbar"), StringView("XL_SCROLLBAR_TEST"),
		StringView("basic2d::ScrollView scroll bar"),
		StringView("A list four times taller than its viewport. The thumb's length must encode the "
				   "ratio and its position must be the exact inverse of the scroll position - both "
				   "checked by equality, since a doubled response and a correct one look alike. The "
				   "bar is grabbable only where a pointing device exists, which is what "
				   "--headless-no-pointer takes away. Inspector: scrollbar.state, scrollbar.scroll, "
				   "scrollbar.reset-taps."),
		TestRegistry_make<ScrollBarLayout>, true},

	TestInfo{StringView("selection"), StringView("XL_SELECTION_TEST"),
		StringView("The scene-wide selection chain"),
		StringView("Two lists and a plain node over one SelectionSystem. One thing is selected at a "
				   "time, scene-wide, and the loser is told; the identity survives its row being "
				   "recycled away, which is when the chain falls back to the owning container; and "
				   "moving the selection between two rows of the same list must not restyle a "
				   "single ancestor - that last one is counted, not looked at, because a "
				   "release-before-retain implementation passes every other check. It also carries "
				   "a real ui::TreeView opted in as an owner, where expanding a category ABOVE "
				   "the selected row must leave the selection on the same element, and hotkey "
				   "subscribers at four depths, which is the only way the deepest-first delivery "
				   "order is observable. Inspector: selection.state, selection.select, "
				   "selection.materialize, selection.node, selection.hotkey-log, "
				   "selection.clear-log, selection.set-consume."),
		TestRegistry_make<SelectionLayout>, true},

	TestInfo{StringView("selection-nav"), StringView("XL_SELECTION_NAV_TEST"),
		StringView("Arrow navigation of the scene's selection"),
		StringView("A grid of selectable nodes and two trees opted in as selection owners, one of "
				   "them right-to-left. An arrow steps inside the owner first and at its edge moves "
				   "to the closest drawn candidate in that direction; an arrow taken by the ordinary "
				   "key route or held back by an Exclusive focus group never moves the selection. "
				   "Inspector: selection-nav.state, selection-nav.select, selection-nav.move, "
				   "selection-nav.eat, selection-nav.modal, selection-nav.hidden."),
		TestRegistry_make<SelectionNavLayout>, true},

	TestInfo{StringView("list-selection"), StringView("XL_LIST_SELECTION_TEST"),
		StringView("Multiple selection in lists"),
		StringView("A table and a tree in the multiple selection mode, a table in the single mode and "
				   "a text field. A press picks one row, Ctrl toggles one, Shift takes the run from "
				   "the anchor, Ctrl+Shift adds it; Shift+Up/Down extend the run and Ctrl+A takes "
				   "every row, but not while the field has the caret. A set of rows anchors the "
				   "scene's selection on the list. Inspector: list-selection.state, "
				   "list-selection.select, list-selection.expand, list-selection.focus-field."),
		TestRegistry_make<ListSelectionLayout>, true},

	TestInfo{StringView("marquee"), StringView("XL_MARQUEE_TEST"),
		StringView("A rubber band over lists"),
		StringView("A table with a reorder grip and a header, a tree and a grid of tiles, each with a "
				   "band, and a panel over a corner of the table. A mouse drag sweeps a rectangle: "
				   "what it covers is lit before the release, which applies it once - plain replaces, "
				   "Ctrl toggles, Shift adds; Escape cancels, an edge scrolls, a finger pans. "
				   "Inspector: marquee.state, marquee.set, marquee.select, marquee.expand, "
				   "marquee.scroll, marquee.insert, marquee.reset."),
		TestRegistry_make<MarqueeLayout>, true},
};

// src/text - text shaping
static const TestInfo s_textTests[] = {
	TestInfo{StringView("shaping"), StringView("XL_SHAPING_TEST"), StringView("Text shaping"),
		StringView("Rows of the same text with shaping and bidi off, then on: kerning, ligatures, "
				   "Arabic joining and RTL order must differ between them."),
		TestRegistry_make<ShapingLayout>},
	TestInfo{StringView("markdown"), StringView("XL_MARKDOWN_TEST"), StringView("ui::MarkdownView"),
		StringView("A Markdown document as scene nodes: every block is a node named after its tag, "
				   "every inline construct is a style range resolved through the CSS cascade, and "
				   "an image is a box the text leaves for it rather than a break in the "
				   "paragraph. A paragraph re-wraps when the view narrows. Any range of the "
				   "document hands back the markup that produced it, a drag selects across blocks "
				   "without scrolling the document under it, and a copy puts the original "
				   "markdown on the clipboard beside the readable text. A link into the document "
				   "scrolls to its anchor, which is what makes footnotes work. Inspector: "
				   "markdown.dump, markdown.flow, markdown.range, markdown.selection, "
				   "markdown.select, markdown.select-all, markdown.clear-selection, "
				   "markdown.point, markdown.position-point, markdown.copy, "
				   "markdown.clipboard-read, markdown.clipboard-state, markdown.source, "
				   "markdown.file, markdown.width, markdown.style, markdown.app-style, "
				   "markdown.inline-styles, markdown.images, markdown.anchors, "
				   "markdown.activate-link."),
		TestRegistry_make<MarkdownLayout>},
};

// src/template - pug templates and the template-system cascade
static const TestInfo s_templateTests[] = {
 TestInfo{StringView("uigen"), StringView("XL_UIGEN_TEST"), StringView("Generated HTML/CSS"),
  StringView("Static typed widgets with source CSS and embedded resources."),
  TestRegistry_make<GeneratedLayout>},
	TestInfo{StringView("pug"), StringView("XL_PUG_TEST"), StringView("Pug template + CSS"),
		StringView("Node tree built from a pug template and styled by selectors. The buttons flip "
				   "a class, swap the whole stylesheet, and re-run the template."),
		TestRegistry_make<PugLayout>},

	TestInfo{StringView("pug-cascade"), StringView("XL_PUG_CASCADE_TEST"), StringView("Pug template cascade"),
		StringView("The inner template uses a function and a variable it never defines: both must "
				   "resolve through the outer template system."),
		TestRegistry_make<PugCascadeLayout>},
};

// src/render - what reaches the screen
static const TestInfo s_renderTests[] = {
	TestInfo{StringView("render-level"), StringView("XL_RENDER_LEVEL_TEST"), StringView("RenderingLevel passes"),
		StringView("Rows 1 and 3 must each show four identical boxes over the blue strip; row 2 "
				   "must show none - behind opaque geometry every level is hidden. Row 4: two "
				   "surface boxes in front of a translucent strip must both show - the one over it "
				   "drawn in painter's order, the one beside it left in the surface pass "
				   "(render-level.state, render-level.apart)."),
		TestRegistry_make<RenderLevelLayout>},

	TestInfo{StringView("scale9"), StringView("XL_SCALE9_TEST"), StringView("Scale9Sprite geometry"),
		StringView("Three nine-slice sprites over one bundled picture: the whole image, a sub-rect "
				   "of it, and one with a side left at zero. The corners must keep the four "
				   "declared sizes at ANY content size while the edges stretch along one axis "
				   "only; the slice is measured in pixels of the FRAGMENT, so the sub-rect sprite "
				   "must come out with the same view geometry and different texture coordinates; a "
				   "zero side emits six quads rather than nine; and a slice that leaves no middle "
				   "is refused with the numbers and drawn as a plain sprite. Drive it over the "
				   "inspector: scale9.state, scale9.set-slice, scale9.set-size, "
				   "scale9.set-fill-center, scale9.set-texture-rect, scale9.set-autofit."),
		TestRegistry_make<Scale9Layout>, true},

	TestInfo{StringView("canvas"), StringView("XL_CANVAS_TEST"), StringView("Canvas view"),
		StringView("Three markers at known world positions inside one ui::CanvasView - the widget "
				   "three editor canvases and an image viewer had each written by hand. The "
				   "arithmetic is asserted with no window at all; what only a window answers is "
				   "whether the widget's TRANSFORM agrees with it, so every marker is reported "
				   "twice - where Viewport::toScreen says it lands, and where the live node "
				   "actually is. Drive it over the inspector: canvas.state, canvas.set-view, "
				   "canvas.zoom-at, canvas.wheel, canvas.fit, canvas.set-clipped, canvas.limits."),
		TestRegistry_make<CanvasViewLayout>, true},

	TestInfo{StringView("resource-upload"), StringView("XL_RESOURCE_UPLOAD_TEST"),
		StringView("Sampled image upload"),
		StringView("A 128x128 image with four distinct colour quadrants, compiled by the render server."),
		TestRegistry_make<ResourceUploadLayout>, true},

	TestInfo{StringView("damage"), StringView("XL_DAMAGE_TEST"), StringView("Damage tracking"),
		StringView("A red square jumps in discrete steps beside a static grey one. Exactly one red "
				   "square must be visible at any moment - a second one is a trail."),
		TestRegistry_make<DamageLayout>, true},

	TestInfo{StringView("label-fill"), StringView("XL_LABEL_FILL_TEST"),
		StringView("Label bounds, from the quads or from the layout"),
		StringView("A grid of labels in three scripts. label-fill.bench writes their quads again "
				   "and reads the damage box in both modes of Label::setBoundsFromLayout; "
				   "label-fill.fill sets how many labels and how long."),
		TestRegistry_make<LabelFillLayout>, true},

	TestInfo{StringView("font-persistent"), StringView("XL_FONT_PERSISTENT_TEST"),
		StringView("Persistent glyphs over many blocks"),
		StringView("Labels with persistent glyph data, each of its own size and characters. "
				   "font-persistent.show shows the first N; font-persistent.state says how many "
				   "of their glyphs the atlas lacks."),
		TestRegistry_make<FontPersistentLayout>, true},

	TestInfo{StringView("gradient"), StringView("XL_GRADIENT_TEST"),
		StringView("Gradients and outlines"),
		StringView("A box shaded left to right by a two-colour gradient above a teal box with a dark "
				   "outline. gradient.step swaps the gradient's colours."),
		TestRegistry_make<GradientLayout>, true},

	TestInfo{StringView("frame-capture"), StringView("XL_FRAME_CAPTURE_TEST"),
		StringView("Capturing a rectangle of the frame as a texture"),
		StringView("Two 2x2 colour blocks side by side. The left one is drawn; the right one is a "
				   "cutout of the frame, so after frame-capture.request and one more frame the two "
				   "must be identical - a swapped quadrant means a flipped or misplaced copy."),
		TestRegistry_make<FrameCaptureLayout>, true},
};

// src/window - windows and the render graphs behind them
static const TestInfo s_windowTests[] = {
	TestInfo{StringView("geometry"), StringView("XL_GEOMETRY_TEST"), StringView("Window geometry protocol"),
		StringView("What the scene can learn about its own window: position and logical size read "
				   "through getWindowGeometry(), and Scene::handleWindowGeometryChanged firing when "
				   "the window changes. A second Root window is opened at a REQUESTED position and "
				   "read back, which is the save/restore round trip through WindowInfo::rect. Drive "
				   "it over the inspector: geometry.state, geometry.open-second, window geometry."),
		TestRegistry_make<GeometryLayout>, true},

	TestInfo{StringView("multi-window"), StringView("XL_MULTIWINDOW_TEST"), StringView("Two Root windows, one font atlas"),
		StringView("A second top-level window opens with the same string as the first; both must "
				   "render it identically, because the atlas they sample is the same object."),
		TestRegistry_make<MultiWindowLayout>},

	TestInfo{StringView("queue-cache"), StringView("XL_QUEUE_CACHE_TEST"),
		StringView("One compiled render graph, many windows"),
		StringView("A render queue is built and compiled before any of the windows that use it "
				   "exist; three secondary windows then open on that same compiled graph."),
		TestRegistry_make<QueueCacheLayout>},

	TestInfo{StringView("frame-request"), StringView("XL_FRAME_REQUEST_TEST"),
		StringView("A window asks for its frames"),
		StringView("Each frame-request command changes the scene once from outside a frame; the "
				   "window must draw the change and then stop asking. Nothing moves on its own."),
		TestRegistry_make<FrameRequestLayout>, true},
};

// src/drag - the drag-and-drop protocol
static const TestInfo s_dragTests[] = {
	TestInfo{StringView("drag-basic"), StringView("XL_DRAG_BASIC_TEST"),
		StringView("Drag protocol: roster, bracket, topmost-wins"),
		StringView("A target exists for a drag only while it is DRAWN, so the hidden one must never "
				   "be entered and of the two overlapping ones only the one on top may receive. "
				   "enter/leave must bracket in every path out, cancellation included, a drag must "
				   "complete exactly once, and the drop must survive destroying its own source - "
				   "which is what an ordinary Move does. The run must end with 0 failures. "
				   "Inspector: drag-basic.targets."),
		TestRegistry_make<DragBasicLayout>},

	TestInfo{StringView("drag-actions"), StringView("XL_DRAG_ACTIONS_TEST"),
		StringView("Drag actions and the cursor"),
		StringView("The source offers a mask, the modifier states a PREFERENCE and the target has "
				   "the last word: a Copy-only target must not refuse a drag held under Shift, it "
				   "must answer Copy. The cursor is the visible half of the same state and comes "
				   "from the window-wide layer the drag system owns, because during a drag the "
				   "pointer is over the target and nothing the source owns can set it. The run must "
				   "end with 0 failures."),
		TestRegistry_make<DragActionsLayout>},

	TestInfo{StringView("drag-payload"), StringView("XL_DRAG_PAYLOAD_TEST"),
		StringView("Drag payload: lazy encoding, clipboard round trip"),
		StringView("One offer read two ways. Listing types, matching them and choosing one must "
				   "materialize NO bytes, and a drop that takes the live object must not encode at "
				   "all - otherwise every hover over every target would serialize the payload "
				   "again. RUN THIS ONE HEADLESS: the clipboard round trip is deterministic only "
				   "where the controller keeps the data in process. The run must end with 0 "
				   "failures."),
		TestRegistry_make<DragPayloadLayout>},

	TestInfo{StringView("drag-text"), StringView("XL_DRAG_TEXT_TEST"),
		StringView("A text field receiving a drop"),
		StringView("Dropping text and pasting it are one feature, matched by the same type rule and "
				   "inserted at the same caret - including where they are allowed to differ: a "
				   "read-only field must refuse both, and neither may invent a type the payload "
				   "never offered. The run must end with 0 failures."),
		TestRegistry_make<DragTextLayout>},

	TestInfo{StringView("drag-external"), StringView("XL_DRAG_EXTERNAL_TEST"),
		StringView("A drag from another application"),
		StringView("An OS drag injected at the native window, with an offer standing in for the "
				   "platform. It must reach the same targets as an in-process drag, answer the OS "
				   "on every step, read its data only asynchronously, and finish the OS offer once "
				   "the drop and its read are done - never for a drag that left, and with no action "
				   "for a drop nobody took. The run must end with 0 failures."),
		TestRegistry_make<DragExternalLayout>},
};

// src/dock - the docking system: the split tree, dividers, tabs and the saved layout

static const TestInfo s_dockTests[] = {
	TestInfo{StringView("dock-layout"), StringView("XL_DOCK_LAYOUT_TEST"),
		StringView("Dock split tree, minimums and tiling"),
		StringView("Every frame and divider is a FLAT child of the dock root, tiled from the tree "
				   "alone: the rects must cover the root exactly, with no overlap and no gap, and "
				   "a constraint must only ever get stronger - a frame can never come out smaller "
				   "than the largest panel parked in it. The run must end with 0 failures. "
				   "Inspector: dock-layout.layout."),
		TestRegistry_make<DockLayoutLayout>},

	TestInfo{StringView("dock-splitter"), StringView("XL_DOCK_SPLITTER_TEST"),
		StringView("Dock dividers: clamping and the drag fixed point"),
		StringView("A divider re-derives its split's ratio from where it landed, clamped so neither "
				   "side goes below its propagated minimum. The derivation works in ratio space, so "
				   "a hundred small deltas must land exactly where one large one does - whether or "
				   "not a layout pass ran in between. The run must end with 0 failures."),
		TestRegistry_make<DockSplitterLayout>},

	TestInfo{StringView("dock-tabs"), StringView("XL_DOCK_TABS_TEST"),
		StringView("Dock tabs, lazy panel content and the drop zones"),
		StringView("A panel's node is built once and then survives everything - switching tabs, "
				   "reordering, being dragged into another frame, the source frame collapsing "
				   "behind it - which is why the build count is what this asserts. Plus the zone "
				   "model: the strip beats the body, an edge band beats the middle, and dropping a "
				   "lone panel back into its own frame is not a drop. 0 failures. Inspector: "
				   "dock-tabs.hit-test, dock-tabs.builds."),
		TestRegistry_make<DockTabsLayout>},

	TestInfo{StringView("dock-persist"), StringView("XL_DOCK_PERSIST_TEST"),
		StringView("Dock save / rearrange / restore"),
		StringView("The saved value carries the shape and the membership and nothing else - no "
				   "rects, no node ids, no titles - so a restore must rebuild the arrangement from "
				   "the registry alone. A panel the file never mentions stays CLOSED unless it is "
				   "OpenByDefault, and a malformed file must leave what is on screen untouched. "
				   "The run must end with 0 failures."),
		TestRegistry_make<DockPersistLayout>},

	TestInfo{StringView("accordion"), StringView("XL_ACCORDION_TEST"),
		StringView("Accordion beside a dock, over one panel registry"),
		StringView("A dock and a ui::AccordionView sharing one ui::PanelRegistry. A panel dragged "
				   "between them must arrive as the SAME node - the build counter is what says so, "
				   "since a rebuilt panel looks identical and has silently lost its state - and it "
				   "must be parked in exactly one of them at a time. Plus both zone rules, the "
				   "collapse, a save/restore round trip, and that tearing the dock down leaves the "
				   "accordion's panels alone. The run must end with 0 failures. Inspector: "
				   "accordion.sections, accordion.host, accordion.probe."),
		TestRegistry_make<AccordionLayout>},

	TestInfo{StringView("dock-focus"), StringView("XL_DOCK_FOCUS_TEST"),
		StringView("The current dock frame"),
		StringView("A tree beside a nested dock. A press selects what is under it, and the deepest "
				   "frame the selection runs through is current: exactly one frame across both "
				   "docks carries an outline, drawn over the opaque panel. Arrows move inside the "
				   "tree and Enter activates the row. Inspector: dock-focus.state, dock-focus.probe, "
				   "dock-focus.press-select, dock-focus.clear."),
		TestRegistry_make<DockFocusLayout>},
};

// One entry per directory. Nesting is arbitrary - a group may declare `groups` of its own - but the
// source tree is one level deep, so this list is flat as well.
static const TestGroup s_groups[] = {
	TestGroup{StringView("css"), StringView("CSS engine"),
		StringView("Selectors, the cascade, custom properties and live reload of a stylesheet."), {},
		s_cssTests},

	TestGroup{StringView("layout"), StringView("Layout and measurement"),
		StringView("Flex and grid placement, content-driven sizing, margins, resize propagation."),
		{}, s_layoutTests},

	TestGroup{StringView("widgets"), StringView("Widgets"),
		StringView("ui:: widgets taking their look from CSS, and scroll virtualization."), {},
		s_widgetsTests},

	TestGroup{StringView("text"), StringView("Text"),
		StringView("Shaping, kerning, ligatures and bidirectional order."), {}, s_textTests},

	TestGroup{StringView("template"), StringView("Templates"),
		StringView("Scene graphs built from pug templates, and the template-system cascade."), {},
		s_templateTests},

	TestGroup{StringView("render"), StringView("Rendering"),
		StringView("What actually reaches the screen: damage tracking and rendering levels."), {},
		s_renderTests},

	TestGroup{StringView("drag"), StringView("Drag and drop"),
		StringView("The drag protocol, action negotiation, and the payload shared with the "
				   "clipboard."),
		{}, s_dragTests},

	TestGroup{StringView("dock"), StringView("Docking"),
		StringView("Parking panels: the split tree, dividers, tabs and the saved arrangement."), {},
		s_dockTests},

	TestGroup{StringView("window"), StringView("Windows"),
		StringView("A second Root window, and render queues compiled before any window exists."),
		{}, s_windowTests},
};

// Belongs to no group: it is the app itself rather than a test of anything. Selected when no
// variable is set, which is why it is the only entry without one.
static const TestInfo s_rootTests[] = {
	TestInfo{StringView("default"), StringView(), StringView("General demo"),
		StringView("Application menu: the other demos, plus window, monitor and fullscreen "
				   "controls."),
		TestRegistry_make<GeneralLayout>},
};

static const TestGroup s_root{StringView(), StringView("Tests"),
	StringView("Everything this app can show, grouped the way its sources are."), s_groups,
	s_rootTests};

const TestGroup &getTestRegistry() { return s_root; }

// clang-format on

size_t getTestCount(const TestGroup &group) {
	auto ret = group.tests.size();
	for (auto &it : group.groups) { ret += getTestCount(it); }
	return ret;
}

// Depth-first, groups in declaration order: the walk both the environment scan and the path lookup
// are built on.
static const TestInfo *TestRegistry_findByName(const TestGroup &group, StringView name) {
	for (auto &it : group.tests) {
		if (it.name == name) {
			return &it;
		}
	}
	for (auto &it : group.groups) {
		if (auto ret = TestRegistry_findByName(it, name)) {
			return ret;
		}
	}
	return nullptr;
}

static const TestGroup *TestRegistry_findChild(const TestGroup &group, StringView name) {
	for (auto &it : group.groups) {
		if (it.name == name) {
			return &it;
		}
	}
	return nullptr;
}

const TestInfo *findTest(StringView path) {
	StringView r(path);
	auto group = &s_root;

	// Every segment but the last names a group; the last one names the test in it.
	while (true) {
		auto segment = r.readUntil<StringView::Chars<'/'>>();
		if (r.is('/')) {
			++r;
			group = TestRegistry_findChild(*group, segment);
			if (!group) {
				return nullptr;
			}
			continue;
		}

		for (auto &it : group->tests) {
			if (it.name == segment) {
				return &it;
			}
		}

		// A bare id names the same test wherever it sits, so an unqualified name is searched
		// through the whole tree - that is the form the inspector tooling has always used.
		return group == &s_root ? TestRegistry_findByName(s_root, segment) : nullptr;
	}
}

const TestGroup *findTestGroup(StringView path) {
	StringView r(path);
	auto group = &s_root;
	while (!r.empty()) {
		auto segment = r.readUntil<StringView::Chars<'/'>>();
		if (r.is('/')) {
			++r;
		}
		if (segment.empty()) {
			continue;
		}
		group = TestRegistry_findChild(*group, segment);
		if (!group) {
			return nullptr;
		}
	}
	return group;
}

// Builds the path on the way out of the recursion, so a group only appears in it when the test was
// actually found below it.
static bool TestRegistry_buildPath(const TestGroup &group, const TestInfo &info, String &path) {
	for (auto &it : group.tests) {
		if (&it == &info) {
			return true;
		}
	}
	for (auto &it : group.groups) {
		if (TestRegistry_buildPath(it, info, path)) {
			path = path.empty() ? toString(it.name) : toString(it.name, "/", path);
			return true;
		}
	}
	return false;
}

String getTestGroupPath(const TestInfo &info) {
	String path;
	TestRegistry_buildPath(s_root, info, path);
	return path;
}

static const TestInfo *TestRegistry_findByEnv(const TestGroup &group) {
	for (auto &it : group.tests) {
		if (!it.env.empty() && ::getenv(it.env.data()) != nullptr) {
			return &it;
		}
	}
	for (auto &it : group.groups) {
		if (auto ret = TestRegistry_findByEnv(it)) {
			return ret;
		}
	}
	return nullptr;
}

const TestInfo &getSelectedTest() {
	if (auto ret = TestRegistry_findByEnv(s_root)) {
		return *ret;
	}
	// Nothing selected: the front page, which is the last entry of the root group.
	return s_root.tests.back();
}

Rc<basic2d::SceneLayout2d> makeTestLayout(const TestInfo &info) {
	auto layout = info.make();

	// Every entry is handed its own registry record - that is what names the commands it exposes over
	// the inspector socket. The general demo is the one entry deliberately left without a caption:
	// it is the app's front page rather than a test, and TestLayout keys the caption off the title.
	if (auto test = dynamic_cast<TestLayout *>(layout.get())) {
		test->setTestInfo(info);
	}

	return layout;
}

Rc<basic2d::SceneLayout2d> makeSelectedTestLayout() { return makeTestLayout(getSelectedTest()); }

} // namespace stappler::xenolith::app
