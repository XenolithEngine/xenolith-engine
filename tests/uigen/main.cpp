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

#include "SPCommon.h"
#include "XLUiCodegen.h"
#include "SPFilesystem.h"
#include "SPDocStyleContainer.h"

using namespace stappler;
using namespace stappler::xenolith::ui::codegen;

namespace {
size_t s_checks = 0, s_failures = 0;
void check(bool value, StringView name) {
	++s_checks;
	if (!value) {
		++s_failures;
		sprt::cerr << "FAIL: " << name << '\n';
	}
}
struct MemorySource : SourceProvider {
	Map<String, String> files;
	Vector<String> reads;
	String &file(StringView path) {
		auto it = files.find(path);
		if (it == files.end()) {
			it = files.emplace(path.str<Interface>(), String()).first;
		}
		return it->second;
	}
	ReadStatus read(StringView path, String &bytes, String &identity) override {
		reads.emplace_back(path.str<Interface>());
		auto it = files.find(path);
		if (it == files.end()) {
			return ReadStatus::Missing;
		}
		bytes = it->second;
		identity = path.str<Interface>();
		return ReadStatus::Ok;
	}
};
String fingerprint(const Project &p) {
	Value root(Value::Type::ARRAY);
	for (auto &page : p.pages) {
		Value v(Value::Type::DICTIONARY);
		v.setString(page.id, "id");
		Value elements(Value::Type::ARRAY);
		for (auto &e : page.elements) {
			Value item(Value::Type::DICTIONARY);
			item.setString(e.tag, "tag");
			item.setString(e.kind, "kind");
			item.setString(e.text, "text");
			Value attrs(Value::Type::DICTIONARY);
			for (auto &a : e.attributes) { attrs.setString(a.second, a.first); }
			item.setValue(move(attrs), "attrs");
			item.setInteger(e.parent, "parent");
			elements.addValue(move(item));
		}
		v.setValue(move(elements), "elements");
		root.addValue(move(v));
	}
	return data::toString(root);
}
String document(StringView content, StringView head = "") {
	return toString("<!doctype html><html><head><title>Test</title>", head,
			"</head><body><main id=\"root\" data-xl-root>", content, "</main></body></html>");
}
MemorySource simple(StringView content = "<p>Ready</p>", StringView css = "") {
	MemorySource s;
	s.file("project.json") =
			R"({"format":"xenolith.ui","version":1,"unit":"test","entry":"main","home":"main","pages":[{"id":"main","source":"main.html","kind":"page"}],"actions":["apply"]})";
	s.file("main.html") = document(content,
			css.empty() ? StringView()
						: StringView("<link rel=\"stylesheet\" href=\"style.css\">"));
	if (!css.empty()) {
		s.file("style.css") = css.str<Interface>();
	}
	return s;
}
ValidationResult validate(MemorySource &&source) {
	return stappler::xenolith::ui::codegen::validate(source);
}
void expectInvalid(StringView name, MemorySource s, StringView code = {}) {
	auto result = validate(s);
	check(!result.valid(), name);
	check(result.project.pages.empty(), "invalid result exposes no product IR");
	if (!code.empty()) {
		bool found = false;
		for (auto &d : result.diagnostics) {
			if (d.code == code) {
				found = true;
			}
		}
		check(found, name);
	}
}
String allText(const Page &page) {
	String text;
	for (auto &e : page.elements) { text += e.text; }
	return text;
}
void parserTests() {
	check(validate(simple()).valid(), "minimal ordinary document");
	check(allText(validate(simple("<p>  A <strong>  B </strong> C  </p>")).project.pages.front())
					== "A B C",
			"inline whitespace collapses across range boundaries");
	auto image = simple("<img src=icon.svg>");
	image.file("icon.svg") =
			"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"24\" height=\"24\"><path d=\"M0 0 "
			"L24 24\"/></svg>";
	auto asset = validate(image);
	check(asset.valid() && asset.project.assets.size() == 1,
			"SVG resource discovered and read by engine");

	check(validate(simple("<!-- note --><p>Ready</p>")).valid(),
			"HTML comment preserves following tag");
	check(validate(simple("<div></div>", "div {margin:0px; padding:0px 16px; width:0px}")).valid(),
			"zero metric consumes explicit unit in shorthands");
	expectInvalid("zero with invalid unit", simple("<div></div>", "div {padding:0bogus}"),
			"UIGEN_CSS");

	auto unicode = simple("<p>A <strong>bold</strong> &amp; &#x1f642;</p>");
	auto u = validate(unicode);
	check(u.valid(), "inline runs, named and non-BMP entities");
	if (u.valid()) {
		auto f = fingerprint(u.project);
		check(f.find("bold") != maxOf<size_t>(), "inline range retained");
		check(f.find("&amp;") == maxOf<size_t>(), "entity decoded once");
	}
	auto notes =
			simple("<p>Product</p><section data-xl-annotation><unknown data-xl-typo><img "
				   "src=\"absent.svg\">NOTE_SENTINEL</unknown></section>");
	auto nr = validate(notes);
	check(nr.valid(), "excluded semantic errors do not enter validation");
	if (nr.valid()) {
		check(fingerprint(nr.project).find("NOTE_SENTINEL") == maxOf<size_t>(),
				"annotation text absent from IR");
		check(nr.project.dependencies.size() == 2, "annotation resource excluded");
	}
	for (auto pair : {sprt::pair<StringView, StringView>{"<div><p>x</div></p>", "mismatched close"},
			 {"<p>x", "missing closing tag"}, {"<p id=a id=b>x</p>", "duplicate attribute"},
			 {"<div/>", "self-closing container"}, {"<p>&bogus;</p>", "unknown entity"},
			 {"<p>&#xD800;</p>", "surrogate entity"}, {"<p>&#0;</p>", "zero entity"},
			 {"<p><div></div></p>", "block in text"}, {"text<div></div>", "mixed container text"},
			 {"<p id=same>x</p><p id=same>y</p>", "duplicate element id"},
			 {"<p data-xl-widgte=text>x</p>", "unknown extension attribute"},
			 {"<input type=number>", "browser numeric sanitization"},
			 {"<input type=password value=SECRET_SENTINEL>", "initial password"},
			 {"<input data-xl-layout=hex data-xl-input-flags=signed>", "incompatible flags"},
			 {"<input data-xl-return=enter>", "Enter on single line"},
			 {"<input maxlength=-1>", "negative maxlength"},
			 {"<input data-xl-widget=number-field min=5 max=1>", "numeric bounds"},
			 {"<button>Submit</button>", "implicit form submission"},
			 {"<a id=go href=missing.html>Go</a>", "missing navigation file"},
			 {"<a id=go href=main.html data-xl-action=apply>Go</a>",
				 "action and navigation collision"},
			 {"<button type=button id=go data-xl-action=missing>Go</button>", "undeclared action"},
			 {"<label for=missing>Label</label>", "missing label target"},
			 {"<select><option value=a selected>A</option><option value=b " "selected>B</" "opti" "on>" "</" "se" "le" "ct" ">",
				 "two selections"},
			 {"<textarea value=x>y</textarea>", "two textarea initial values"},
			 {"<iframe></iframe>", "unsupported element"},
			 {"<p onclick=execute()>x</p>", "executable attribute"},
			 {"<img src=../outside.png>", "path escape"},
			 {"<img src=https://example.org/image.png>", "network resource"}}) {
		expectInvalid(pair.second, simple(pair.first));
	}
	for (auto css : {"p {unknown: 1px}", "p {box-shadow: 1px 1px red}", "p {position: fixed}",
			 "p {display: block}", "p {padding: 10%}", "p {width: calc(100% - 20px)}",
			 "p::before {color: red}", "[id] {color: red}", "p > > span {color: red}",
			 "@import 'a.css';", "p {color: red", "@media (unknown: 1) {p {color: red}}",
			 "p {width: var(--missing)}", "p {--a:var(--a); width:var(--a)}",
			 "p {outline: 1px solid red}"}) {
		expectInvalid(css, simple("<p>x</p>", css), "UIGEN_CSS");
	}
	check(validate(simple("<input id=\"field\" required data-xl-bind=\"field\" disabled readonly>"))
					.valid(),
			"boolean attributes can precede another attribute");
	for (auto css :
			{"p {background-color:red}", "p {padding:3px}", "p {display:flex}", "p {overflow:auto}",
				"p {position:absolute; margin-left:4px}", "main {display:grid} p {width:50%}"}) {
		expectInvalid("adapter rejects unapplied context", simple("<p>x</p>", css), "UIGEN_CSS");
	}
	auto validCss =
			simple("<p>Styled</p>",
					":root {--a: #abcdef} p {color: var(--a); width: 10px} @media (orientation: "
					"portrait) " "{p {width:20px}}");
	check(validate(validCss).valid(), "variables and media retained");
	auto json = simple();
	for (auto input : {"{\"version\":1,\"version\":1}", "{\"a\":1,\"\\u0061\":2}", "[1,]",
			 "{\"a\":01}", "{\"a\":1e999}", "{\"a\":\"\\ud800\"}", "{} trailing"}) {
		auto s = json;
		s.file("project.json") = input;
		expectInvalid("strict JSON", move(s), "UIGEN_FORMAT");
	}
	for (auto field : {"\"extra\":true,", "\"namespace\":\"class\",", "\"namespace\":12,"}) {
		auto s = json;
		s.file("project.json").insert(1, field, sprt::strlen(field));
		expectInvalid("manifest schema/semantic mismatch", move(s), "UIGEN_FORMAT");
	}
	auto secret = validate(simple("<input type=password value=SECRET_SENTINEL>"));
	check(data::toString(writeDiagnostics(secret)).find("SECRET_SENTINEL") == maxOf<size_t>(),
			"password diagnostics redact value");
	for (auto bytes : {StringView("\xc0\xaf"), StringView("\xed\xa0\x80"),
			 StringView("\xf4\x90\x80\x80"), StringView("\xf0\x9f")}) {
		auto input = simple();
		input.file("main.html") = document(toString("<p>", bytes, "</p>"));
		expectInvalid("invalid Unicode scalar encoding", move(input), "UIGEN_FORMAT");
	}
	for (auto content : {StringView("<a><button type=button>x</button></a>"),
			 StringView("<form><form></form></form>"),
			 StringView("<input data-xl-widget=number-field min=0x12>"),
			 StringView("<br data-xl-widget=unknown>")}) {
		expectInvalid("invalid browser or widget nesting", simple(content));
	}
	for (auto css :
			{StringView("div {width: 0px junk}"), StringView("div {padding:1px 2px 3px 4px 5px}"),
				StringView("div {border-radius:1px / 2px}"), StringView("div {width:inherit}"),
				StringView("** {color:red}"), StringView("div* {color:red}")}) {
		expectInvalid("strict CSS consumption", simple("<div></div>", css), "UIGEN_CSS");
	}
	check(validate(simple("<div><p>x</p></div><p>y</p>",
						   "div > p {color:red} div + p {color:blue} p:nth-child(2) {color:green}"))
					.valid(),
			"source combinators and structural selectors");
	check(validate(simple("<p>A <strong> B </strong> C</p>")).valid(),
			"whitespace across inline boundaries");
	expectInvalid("inline button range cannot use box padding",
			simple("<button type=button><span>x</span></button>", "span {padding:1px}"),
			"UIGEN_CSS");
	expectInvalid("button text and boxes require wrappers",
			simple("<button type=button>word<div></div></button>"), "UIGEN_HTML");
	expectInvalid("typed number does not implement hexadecimal drafts",
			simple("<input type=text data-xl-widget=number-field data-xl-layout=hex>"),
			"UIGEN_ATTRIBUTE");
	check(validate(simple("<button type=button><span>x</span><div></div></button>")).valid(),
			"explicit button children retained");
	check(allText(validate(simple("<pre>\n  A\n B</pre>")).project.pages.front()) == "  A\n B",
			"pre strips initial LF and preserves other whitespace");
	expectInvalid("body structural position counts head",
			simple("<p><strong>x</strong></p>", "body:nth-child(2) p strong {padding:1px}"),
			"UIGEN_CSS");
	expectInvalid("document root has structural index one",
			simple("<p><strong>x</strong></p>", ":root:first-child p strong {padding:1px}"),
			"UIGEN_CSS");
	auto marker = simple();
	marker.file("main.html") = toString(
			"<!doctype html><html><head></head><body><main id=root data-xl-root></main><aside "
			"data-xl-annotation=yes>note</aside></body></html>");
	expectInvalid("annotation sibling marker remains boolean", move(marker), "UIGEN_ATTRIBUTE");
	auto ancestor = simple();
	ancestor.file("main.html") =
			"<!doctype html><html class=\"a&#32;b\"><head></head><body><main id=root "
			"data-xl-root><p>x</p></main></body></html>";
	auto ar = validate(ancestor);
	check(ar.valid()
					&& ar.project.pages.front().elements.front().attributes.find("class")->second
							== "a b",
			"ancestor attributes decode entities once");
	auto jsonSpace = simple();
	jsonSpace.file("project.json").insert(0, 1, '\f');
	expectInvalid("JSON rejects HTML-only whitespace", move(jsonSpace), "UIGEN_FORMAT");
	auto utf = simple();
	utf.file("main.html") = document("<p>\xff</p>");
	expectInvalid("invalid UTF-8", move(utf), "UIGEN_FORMAT");
	auto headMedia = simple();
	headMedia.file("main.html") = document("<p>x</p>", "<style media=print>p {color:red}</style>");
	expectInvalid("head media attribute is explicit", move(headMedia), "UIGEN_ATTRIBUTE");
	check(validate(simple("<p>x</p>", "body:nth-child(2) {background-color:red}")).valid(),
			"body retains metadata head sibling position");
	auto crlf = simple("<p>\r\nA &amp; B\r</p>");
	auto lf = simple("<p>\nA &amp; B\n</p>");
	check(fingerprint(validate(crlf).project) == fingerprint(validate(lf).project),
			"newline normalization");
	auto diagnostic = validate(simple("<p>\n\xd0\x96<span data-xl-typo=x>x</span></p>"));
	bool location = false;
	for (auto &d : diagnostic.diagnostics) {
		if (d.code == "UIGEN_ATTRIBUTE") {
			location = d.source.line == 2 && d.source.column == 8;
		}
	}
	check(location, "diagnostic column counts Unicode scalars");
}
void fixtureTests(StringView root) {
	MemorySource s;
	for (auto name : {"project.json", "home.html", "form.html", "confirm.html", "product.css",
			 "RobotoFlex.ttf"}) {
		s.file(name) = filesystem::readTextFile<Interface>(FileInfo(toString(root, '/', name)));
	}
	auto r = validate(s);
	if (!r.valid()) {
		sprt::cerr << data::toString(writeDiagnostics(r)) << '\n';
	}
	check(r.valid(), "stage-0 fixture validates through reusable API");
	if (!r.valid()) {
		return;
	}
	check(r.project.pages.size() == 3 && r.project.dependencies.size() == 6,
			"fixture pages and product dependencies");
	String fp = fingerprint(r.project);
	check(fp.find("REVIEW_ONLY_SENTINEL") == maxOf<size_t>()
					&& fp.find("review.svg") == maxOf<size_t>(),
			"review material absent");
	check(fp.find("Demo & Test") != maxOf<size_t>(), "field value decoded");
	Map<String, bool> operations;
	for (auto &p : r.project.pages) {
		for (auto &nav : p.navigation) { operations[nav.operation] = true; }
	}
	check(operations.size() == 6, "all six navigation operations resolved");
	check(fp == fingerprint(validate(s).project), "deterministic IR");
	for (auto &path : s.reads) {
		check(path != "review.css" && path != "review.svg", "review resources never read");
	}
	FileSourceProvider disk(root);
	auto d = validate(disk);
	check(d.valid() && fp == fingerprint(d.project), "disk and supplied sources agree");
	auto emitted = generate(s);
	check(emitted.valid() && emitted.artifacts.size() == 6, "in-memory artifact API");
	check(emitted.artifacts.find("minimal.gen.cpp")->second.find("Rc<TextInput>::create")
					!= maxOf<size_t>(),
			"emitter constructs concrete widgets");
	check(emitted.artifacts.find("minimal.gen.cpp")->second.find("REVIEW_ONLY_SENTINEL")
					== maxOf<size_t>(),
			"in-memory output excludes review");
	auto repeated = generate(s);
	check(emitted.artifacts == repeated.artifacts, "in-memory artifacts deterministic");
	expectInvalid("important priority is not applied", simple("<p>x</p>", "p{color:red!important}"),
			"UIGEN_CSS");
	expectInvalid("mixed deferred and literal shorthand",
			simple("<p>x</p>", "main{--p:10px;padding:var(--p);padding-left:2px}"), "UIGEN_CSS");

	expectInvalid("translucent text color is not an isolated native property",
			simple("<p>x</p>", "p {color:rgba(1,2,3,.5)}"), "UIGEN_CSS");
	auto broken = s;
	auto &home = broken.file("home.html");
	auto at = home.find("id=\"workspace\"");
	home.replace(at, 14, "id=\"different\"");
	expectInvalid("overlay mount checked in all underlying pages", move(broken),
			"UIGEN_NAVIGATION");
}
bool validTree(const Project &project) {
	for (auto &page : project.pages) {
		if (page.root >= page.elements.size()) {
			return false;
		}
		for (size_t n = 0; n < page.elements.size(); ++n) {
			auto &e = page.elements[n];
			if (e.parent != NoElement && e.parent >= page.elements.size()) {
				return false;
			}
			for (auto child : e.children) {
				if (child >= page.elements.size() || page.elements[child].parent != n) {
					return false;
				}
			}
		}
	}
	return true;
}
void fuzzTests() {
	auto baseline = simple();
	auto original = baseline.file("main.html");
	for (size_t n = 0; n < original.size(); ++n) {
		auto s = baseline;
		s.file("main.html") = String(original.data(), n);
		auto r = validate(s);
		check(!r.valid(), "truncated HTML refused");
	}
	uint32_t random = 0x19'56ab;
	for (size_t iteration = 0; iteration < 1'500; ++iteration) {
		auto s = simple("<p>Fuzz</p>", "p {color: red; width: 10px}");
		auto key = iteration % 3 == 0 ? "main.html"
				: iteration % 3 == 1  ? "style.css"
									  : "project.json";
		auto &input = s.file(key);
		for (size_t k = 0; k < 3; ++k) {
			random = random * 1'664'525 + 1'013'904'223;
			input[random % input.size()] = char((random >> 16) & 127);
		}
		auto r = validate(s);
		check(r.valid() ? validTree(r.project) : r.project.pages.empty(),
				"mutated input exposes consistent IR or no product");
	}
}
} // namespace
int main(int argc, const char *argv[]) {
	return perform_main(argc, argv, [&] {
		parserTests();
		if (argc > 1) {
			fixtureTests(argv[1]);
		} else {
			check(false, "fixture directory argument required");
		}
		fuzzTests();
		sprt::cout << s_checks << " checks, " << s_failures << " failures\n";
		return s_failures ? 1 : 0;
	});
}
