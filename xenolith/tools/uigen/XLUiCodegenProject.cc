/**
Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>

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

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::codegen::detail {

static bool keys(Context &ctx, const Value &v, StringView allowed, SourceSpan source) {
	if (!v.isDictionary()) {
		ctx.error("UIGEN_FORMAT", "Expected an object", source);
		return false;
	}
	bool ok = true;
	for (auto &it : v.asDict()) {
		if (!word(it.first, allowed)) {
			ctx.error("UIGEN_FORMAT", "Unknown object field", source);
			ok = false;
		}
	}
	return ok;
}
static bool requiredString(Context &ctx, const Value &v, StringView key, SourceSpan s) {
	if (!v.isString(key) || v.getString(key).empty()) {
		ctx.error("UIGEN_FORMAT", toString("Expected nonempty string: ", key), s);
		return false;
	}
	return true;
}
static bool cppName(StringView s) {
	if (s.empty() || !(alpha(s.front()) || s.front() == '_') || s.starts_with("__")
			|| (s.size() > 1 && s.front() == '_' && s[1] >= 'A' && s[1] <= 'Z')) {
		return false;
	}
	for (char c : s) {
		if (!alpha(c) && !digit(c) && c != '_') {
			return false;
		}
	}
	return !word(s,
			"alignas alignof and and_eq asm atomic_cancel atomic_commit atomic_noexcept auto "
			"bitand bitor bool break case catch char char8_t char16_t char32_t class compl concept "
			"const consteval constexpr constinit const_cast continue co_await co_return co_yield "
			"decltype default delete do double dynamic_cast else enum explicit export extern false "
			"float for friend goto if inline int long mutable namespace new noexcept not not_eq "
			"nullptr operator or or_eq private protected public reflexpr register reinterpret_cast "
			"requires return short signed sizeof static static_assert static_cast struct switch "
			"synchronized template this thread_local throw true try typedef typeid typename union "
			"unsigned using virtual void volatile wchar_t while xor xor_eq");
}
static bool number(StringView s, double &n) {
	if (s.empty()) {
		return false;
	}
	size_t pos = 0;
	if (s[pos] == '+' || s[pos] == '-') {
		++pos;
	}
	size_t digits = 0;
	while (pos < s.size() && digit(s[pos])) {
		++pos;
		++digits;
	}
	if (pos < s.size() && s[pos] == '.') {
		++pos;
		while (pos < s.size() && digit(s[pos])) {
			++pos;
			++digits;
		}
	}
	if (!digits) {
		return false;
	}
	if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
		++pos;
		if (pos < s.size() && (s[pos] == '+' || s[pos] == '-')) {
			++pos;
		}
		size_t start = pos;
		while (pos < s.size() && digit(s[pos])) { ++pos; }
		if (start == pos) {
			return false;
		}
	}
	if (pos != s.size()) {
		return false;
	}
	auto t = copy(s);
	char *end = nullptr;
	n = ::strtod(t.c_str(), &end);
	return end == t.c_str() + t.size() && sprt::isfinite(n);
}
static bool unsignedInteger(StringView s) {
	if (s.empty()) {
		return false;
	}
	for (char c : s) {
		if (!digit(c)) {
			return false;
		}
	}
	auto r = s.readInteger();
	return r && s.empty() && r.get() >= 0;
}

static void recordAsset(Context &ctx, StringView path, StringView kind) {
	for (auto &a : ctx.result.project.assets) {
		if (a.path == path) {
			return;
		}
	}
	ctx.result.project.assets.emplace_back(Resource{copy(path), copy(kind)});
}

static bool manifest(Context &ctx, size_t file) {
	auto s = ctx.span(file);
	Value parsed;
	JsonReader parser{ctx, file, StringView(ctx.sources[file].text)};
	if (!parser.value(parsed)) {
		return false;
	}
	parser.ws();
	if (parser.pos != parser.text.size()) {
		parser.fail();
		return false;
	}
	const Value &doc = parsed;
	if (!keys(ctx, doc,
				"format version unit namespace entry home pages actions widgets resources fonts",
				s)) {
		return false;
	}
	if (doc.getString("format") != "xenolith.ui" || !doc.isInteger("version")
			|| doc.getInteger("version") != 1) {
		ctx.error("UIGEN_FORMAT", "Expected xenolith.ui version 1", s);
	}
	for (auto key : {"unit", "entry", "home"}) { requiredString(ctx, doc, key, s); }
	auto &p = ctx.result.project;
	p.unit = doc.getString("unit");
	p.nameSpace = doc.hasValue("namespace") ? doc.getString("namespace") : String("app");
	p.entry = doc.getString("entry");
	p.home = doc.getString("home");
	if (!cppName(p.unit)) {
		ctx.error("UIGEN_FORMAT", "unit must be a nonreserved C++ identifier", s);
	}
	StringView ns(p.nameSpace);
	if (ns.empty()) {
		ctx.error("UIGEN_FORMAT", "namespace must not be empty", s);
	}
	while (!ns.empty()) {
		auto n = ns.find("::");
		if (!cppName(ns.sub(0, n))) {
			ctx.error("UIGEN_FORMAT", "Invalid C++ namespace", s);
			break;
		}
		if (n == maxOf<size_t>()) {
			break;
		}
		ns += n + 2;
		if (ns.empty()) {
			ctx.error("UIGEN_FORMAT", "Trailing namespace separator", s);
		}
	}
	if (!doc.isArray("pages") || doc.getArray("pages").empty()
			|| doc.getArray("pages").size() > 256) {
		ctx.error("UIGEN_FORMAT", "pages must contain 1 to 256 entries", s);
		return false;
	}
	Map<String, bool> ids, files;
	for (auto &v : doc.getArray("pages")) {
		if (!keys(ctx, v, "id source kind mount capture", s)) {
			continue;
		}
		for (auto key : {"id", "source", "kind"}) { requiredString(ctx, v, key, s); }
		Page page;
		page.id = v.getString("id");
		page.kind = v.getString("kind");
		page.mount = v.getString("mount");
		page.capture = v.getString("capture");
		if (!id(page.id) || !ids.emplace(page.id, true).second) {
			ctx.error("UIGEN_ID", "Invalid or duplicate page id", s, page.id);
		}
		if (!word(page.kind, "page overlay")) {
			ctx.error("UIGEN_FORMAT", "Page kind must be page or overlay", s, page.id);
		}
		if (page.kind == "overlay") {
			if (!v.isString("mount") || !id(page.mount, false) || !v.isString("capture")
					|| !word(page.capture, "modal surface")) {
				ctx.error("UIGEN_FORMAT", "Overlay requires mount and modal/surface capture", s,
						page.id);
			}
		} else if (v.hasValue("mount") || v.hasValue("capture")) {
			ctx.error("UIGEN_FORMAT", "Ordinary page cannot declare overlay fields", s, page.id);
		}
		String path;
		if (ctx.reference(ctx.sources[file].path, v.getString("source"), path, s)) {
			size_t source;
			if (ctx.load(path, source)) {
				page.source = ctx.sources[source].path;
				if (!files.emplace(page.source, true).second) {
					ctx.error("UIGEN_FORMAT", "Pages cannot alias the same source file", s,
							page.id);
				}
			}
		}
		p.pages.emplace_back(move(page));
	}
	for (auto key : {"entry", "home"}) {
		bool found = false;
		for (auto &page : p.pages) {
			if (page.id == doc.getString(key) && page.kind == "page") {
				found = true;
			}
		}
		if (!found) {
			ctx.error("UIGEN_NAVIGATION", "entry/home must name an ordinary page", s);
		}
	}
	if (doc.hasValue("actions")) {
		if (!doc.isArray("actions")) {
			ctx.error("UIGEN_FORMAT", "actions must be an array", s);
		}
		Map<String, bool> names;
		for (auto &a : doc.getArray("actions")) {
			if (!a.isString() || !id(a.getString()) || !names.emplace(a.getString(), true).second) {
				ctx.error("UIGEN_ACTION", "Invalid or duplicate action id", s);
			} else {
				p.actions.emplace_back(a.getString());
			}
		}
	}
	p.widgets = doc.hasValue("widgets") ? doc.getValue("widgets") : Value(Value::Type::DICTIONARY);
	if (!p.widgets.isDictionary()) {
		ctx.error("UIGEN_FORMAT", "widgets must be an object", s);
		return false;
	}
	for (auto &w : p.widgets.asDict()) {
		if (!id(w.first)
				|| word(w.first,
						"panel text button image text-input text-view number-field checkbox select " "scroll")
				|| !keys(ctx, w.second, "previewTag", s) || !w.second.isString("previewTag")
				|| !word(w.second.getString("previewTag"),
						"div section span button input textarea select")) {
			ctx.error("UIGEN_WIDGET", "Invalid extension widget declaration", s);
		}
	}
	if (doc.hasValue("resources") && !doc.isDictionary("resources")) {
		ctx.error("UIGEN_FORMAT", "resources must be an object", s);
	}
	for (auto &r : doc.getDict("resources")) {
		String path;
		if (!id(r.first) || !r.second.isString()) {
			ctx.error("UIGEN_RESOURCE", "Invalid resource declaration", s);
		} else if (ctx.reference(ctx.sources[file].path, r.second.getString(), path, s)) {
			p.resources.emplace(r.first, move(path));
		}
	}
	p.fonts = doc.hasValue("fonts") ? doc.getValue("fonts") : Value(Value::Type::ARRAY);
	if (!p.fonts.isArray()) {
		ctx.error("UIGEN_FORMAT", "fonts must be an array", s);
		return false;
	}
	Map<String, bool> faces;
	for (const auto &font : p.fonts.asArray()) {
		if (!keys(ctx, font, "family source weight style", s)) {
			continue;
		}
		requiredString(ctx, font, "family", s);
		requiredString(ctx, font, "source", s);
		auto weight = font.hasValue("weight") ? font.getInteger("weight") : 400;
		auto style = font.hasValue("style") ? font.getString("style") : String("normal");
		if ((font.hasValue("weight") && !font.isInteger("weight")) || weight < 100 || weight > 900
				|| !word(style, "normal italic")) {
			ctx.error("UIGEN_FORMAT", "Invalid font weight/style", s);
		}
		auto family = font.getString("family");
		string::apply_tolower_c(family);
		if (!faces.emplace(toString(family, '/', weight, '/', style), true).second) {
			ctx.error("UIGEN_RESOURCE", "Duplicate font face", s);
		}
		String path;
		size_t asset;
		if (ctx.reference(ctx.sources[file].path, font.getString("source"), path, s)
				&& ctx.load(path, asset, true)) {
			auto &bytes = ctx.sources[asset].text;
			recordAsset(ctx, ctx.sources[asset].path, "font");
			if (!word(filepath::lastExtension(path), "ttf otf") || bytes.size() < 12
					|| !(bytes.compare(0, 4, "OTTO", 4) == 0
							|| (bytes[0] == 0 && bytes[1] == 1 && bytes[2] == 0
									&& bytes[3] == 0))) {
				ctx.error("UIGEN_RESOURCE", "Expected a TTF/OTF font", s);
			}
		}
	}
	return ctx.result.valid();
}

static void validateElements(Context &ctx, Page &page) {
	Map<String, size_t> ids, bindings;
	for (auto &element : page.elements) {
		if (element.children.size() > 32'766) {
			ctx.error("UIGEN_WIDGET", "Too many source siblings for deterministic drawing order",
					element.source, page.id);
		}
	}
	for (size_t n = 0; n < page.elements.size(); ++n) {
		auto &e = page.elements[n];
		if (e.tag.empty() || e.kind == "metadata") {
			continue;
		}
		auto fail = [&](StringView code, StringView message, StringView attribute = {}) {
			auto at = e.attributeSources.find(attribute);
			ctx.error(code, message, at == e.attributeSources.end() ? e.source : at->second,
					page.id, attr(e, "id"));
		};
		for (auto &a : e.attributes) {
			if (StringView(a.first).starts_with("data-xl-")) {
				if (
						!word(a.first,
								"data-xl-root data-xl-widget data-xl-nav data-xl-action " "data-xl-" "o" "n" "-" "ac" "ti" "va" "te" " " "data-xl-on-" "change " "data-xl-on-" "submit " "da" "ta" "-x" "l-" "la" "yo" "ut" " d" "at" "a-" "xl" "-i" "np" "ut" "-f" "la" "gs" " d" "at" "a-" "xl" "-r" "et" "ur" "n " "da" "ta" "-x" "l-" "bi" "n" "d")) {
					fail("UIGEN_ATTRIBUTE", "Unknown data-xl attribute", a.first);
				}
			} else if (!StringView(a.first).starts_with("data-")
					&& !StringView(a.first).starts_with("aria-")
					&& !word(a.first,
							"id class style lang title role type value placeholder disabled " "read" "only" " req" "uire" "d " "chec" "ked " "sele" "cted" " max" "leng" "th " "min " "max " "step" " hre" "f " "src " "alt for name")) {
				fail("UIGEN_ATTRIBUTE", "Unsupported product attribute", a.first);
			}
		}
		if (has(e, "data-xl-root") && n != page.root) {
			fail("UIGEN_HTML", "Nested product root");
		}
		if (has(e, "id")
				&& (!id(attr(e, "id"), false) || !ids.emplace(copy(attr(e, "id")), n).second)) {
			fail("UIGEN_ID", "Invalid or duplicate source id", "id");
		}
		if (has(e, "data-xl-bind")
				&& (!id(attr(e, "data-xl-bind"))
						|| !bindings.emplace(copy(attr(e, "data-xl-bind")), n).second)) {
			fail("UIGEN_ID", "Invalid or duplicate binding id", "data-xl-bind");
		}
		bool extension = ctx.result.project.widgets.hasValue(e.kind);
		if (extension) {
			if (ctx.result.project.widgets.getValue(e.kind).getString("previewTag") != e.tag) {
				fail("UIGEN_WIDGET", "Extension source tag differs from previewTag");
			}
		} else {
			bool compatible = (e.kind == "panel" && panelTag(e.tag))
					|| (e.kind == "scroll" && panelTag(e.tag))
					|| (e.kind == "text" && textTag(e.tag))
					|| (e.kind == "button" && word(e.tag, "button a div"))
					|| (e.kind == "image" && e.tag == "img")
					|| (word(e.kind, "text-input number-field checkbox") && e.tag == "input")
					|| (e.kind == "text-view" && e.tag == "textarea")
					|| (e.kind == "select" && e.tag == "select")
					|| (word(e.tag, "option br") && !has(e, "data-xl-widget"));
			if (!compatible) {
				fail("UIGEN_WIDGET", "Widget kind is incompatible with source tag");
			}
		}
		if (has(e, "type") && !word(e.tag, "input button")) {
			fail("UIGEN_ATTRIBUTE", "type requires input or button");
		}
		for (size_t ancestor = e.parent; ancestor != NoElement;
				ancestor = page.elements[ancestor].parent) {
			auto &a = page.elements[ancestor];
			if ((word(a.tag, "a button")
						&& word(e.kind, "button text-input text-view number-field select checkbox"))
					|| (a.tag == "form" && e.tag == "form")
					|| (a.tag == "label" && e.tag == "label")) {
				fail("UIGEN_HTML", "Invalid nested interactive/form content");
				break;
			}
		}
		if (e.tag == "input") {
			auto type = attr(e, "type");
			if (has(e, "type") && !word(type, "text password url tel checkbox")) {
				fail("UIGEN_WIDGET", "Unsupported input type", "type");
			}
			if ((type == "checkbox") != (e.kind == "checkbox")) {
				fail("UIGEN_WIDGET", "Checkbox type and widget must agree");
			}
			if (type == "password" && !attr(e, "value").empty()) {
				fail("UIGEN_ATTRIBUTE", "Password initial value must be empty", "value");
			}
		}
		if (e.tag == "button" && attr(e, "type") != "button") {
			fail("UIGEN_ATTRIBUTE", "button requires type=button", "type");
		}
		for (auto a : {"disabled", "readonly", "required", "checked", "selected"}) {
			if (has(e, a) && !attr(e, a).empty() && attr(e, a) != a) {
				fail("UIGEN_ATTRIBUTE", "Boolean attribute must be empty or repeat its name", a);
			}
		}
		if (has(e, "readonly") && !fieldKind(e.kind)) {
			fail("UIGEN_ATTRIBUTE", "readonly requires an editable field");
		}
		if (has(e, "checked") && e.kind != "checkbox") {
			fail("UIGEN_ATTRIBUTE", "checked requires checkbox");
		}
		if (has(e, "selected") && e.tag != "option") {
			fail("UIGEN_ATTRIBUTE", "selected requires option");
		}
		if (has(e, "required") && !fieldKind(e.kind) && !word(e.kind, "checkbox select")) {
			fail("UIGEN_ATTRIBUTE", "required requires a control");
		}
		if (has(e, "disabled") && !fieldKind(e.kind) && !word(e.kind, "button checkbox select")
				&& e.tag != "option") {
			fail("UIGEN_ATTRIBUTE", "disabled requires a control");
		}
		if (has(e, "maxlength") && (!fieldKind(e.kind) || !unsignedInteger(attr(e, "maxlength")))) {
			fail("UIGEN_ATTRIBUTE", "maxlength requires a field and nonnegative UTF-16 bound");
		}
		if (has(e, "placeholder") && !fieldKind(e.kind)) {
			fail("UIGEN_ATTRIBUTE", "placeholder requires a field");
		}
		if (has(e, "value") && !fieldKind(e.kind) && !word(e.kind, "checkbox select")
				&& e.tag != "option") {
			fail("UIGEN_ATTRIBUTE", "value requires a control or option");
		}
		double low = 0, high = 0, step = 0;
		for (auto a : {"min", "max", "step"}) {
			double value;
			if (has(e, a) && (e.kind != "number-field" || !number(attr(e, a), value))) {
				fail("UIGEN_ATTRIBUTE",
						"Numeric constraint requires number-field and finite decimal scalar", a);
			}
		}
		if (has(e, "min") && has(e, "max") && number(attr(e, "min"), low)
				&& number(attr(e, "max"), high) && low > high) {
			fail("UIGEN_ATTRIBUTE", "min exceeds max");
		}
		if (has(e, "step") && number(attr(e, "step"), step) && step <= 0) {
			fail("UIGEN_ATTRIBUTE", "step must be positive");
		}
		auto layout = attr(e, "data-xl-layout");
		if (has(e, "data-xl-layout")
				&& (!fieldKind(e.kind)
						|| !word(layout,
								"auto text integer decimal hex phone ipv4 ipv6 host-url"))) {
			fail("UIGEN_ATTRIBUTE", "Invalid input layout");
		}
		if (has(e, "data-xl-return")
				&& (!fieldKind(e.kind)
						|| !word(attr(e, "data-xl-return"), "inherit done next enter")
						|| (attr(e, "data-xl-return") == "enter" && e.kind != "text-view"))) {
			fail("UIGEN_ATTRIBUTE", "Invalid return hint");
		}
		Map<String, bool> flags;
		StringView rest = attr(e, "data-xl-input-flags");
		if (has(e, "data-xl-input-flags") && !fieldKind(e.kind)) {
			fail("UIGEN_ATTRIBUTE", "Input flags require a field");
		}
		while (!(rest = trim(rest)).empty()) {
			size_t end = 0;
			while (end < rest.size() && !space(rest[end])) { ++end; }
			auto f = rest.sub(0, end);
			rest += end;
			if (!word(f, "signed hex-prefix ipv6-brackets ipv6-zone")
					|| !flags.emplace(copy(f), true).second
					|| (f == "signed" && !word(layout, "integer decimal"))
					|| (f == "hex-prefix" && layout != "hex")
					|| (f.starts_with("ipv6-") && layout != "ipv6")) {
				fail("UIGEN_ATTRIBUTE", "Invalid, repeated or incompatible input flag");
			}
		}
		bool action = false;
		for (auto a : {"data-xl-action", "data-xl-on-activate", "data-xl-on-change",
				 "data-xl-on-submit"}) {
			if (!has(e, a)) {
				continue;
			}
			action = true;
			auto name = attr(e, a);
			bool found = false;
			for (auto &v : ctx.result.project.actions) {
				if (v == name) {
					found = true;
				}
			}
			if (!found || attr(e, "id").empty()) {
				fail("UIGEN_ACTION", "Action source requires id and a declared action", a);
			}
			bool allowed = word(a, "data-xl-action data-xl-on-activate")
					? word(e.kind, "button checkbox select text-input text-view number-field")
					: StringView(a) == "data-xl-on-submit"
					? fieldKind(e.kind)
					: (fieldKind(e.kind) || word(e.kind, "checkbox select"));
			if (!allowed) {
				fail("UIGEN_ACTION", "Event is not supported by this widget", a);
			}
		}
		if (has(e, "data-xl-action") && has(e, "data-xl-on-activate")) {
			fail("UIGEN_ACTION", "Action aliases cannot coexist");
		}
		if (has(e, "href") || has(e, "data-xl-nav")) {
			auto op = has(e, "data-xl-nav") ? attr(e, "data-xl-nav") : StringView("push");
			if (!word(op, "push replace back home open-overlay close-overlay") || e.kind != "button"
					|| attr(e, "id").empty() || action) {
				fail("UIGEN_NAVIGATION",
						"Navigation requires one operation, a button kind, id and no action");
			}
			if (word(op, "push replace open-overlay") && !has(e, "href")) {
				fail("UIGEN_NAVIGATION", "Target operation requires href");
			}
			String target;
			if (has(e, "href")) {
				String path;
				size_t file;
				if (ctx.reference(page.source, attr(e, "href"), path, e.source)
						&& ctx.load(path, file)) {
					for (auto &p : ctx.result.project.pages) {
						if (p.source == ctx.sources[file].path) {
							target = p.id;
							if ((op == "open-overlay") != (p.kind == "overlay")
									&& word(op, "push replace open-overlay")) {
								fail("UIGEN_NAVIGATION", "Operation and target page kind disagree");
							}
						}
					}
					if (target.empty()) {
						fail("UIGEN_NAVIGATION", "href does not name a manifest page");
					}
				}
			}
			page.navigation.emplace_back(Navigation{n, copy(op), move(target)});
		}
		if (e.tag == "img") {
			String path;
			size_t file;
			if (ctx.reference(page.source, attr(e, "src"), path, e.source)
					&& ctx.load(path, file, true)) {
				recordAsset(ctx, ctx.sources[file].path, "image");
				auto ext = filepath::lastExtension(path);
				StringView b;
				b.set(ctx.sources[file].text.data(), ctx.sources[file].text.size());
				bool ok = (ext == "svg" && b.find("<svg") != maxOf<size_t>())
						|| (ext == "png" && b.starts_with(StringView("\x89PNG\r\n\x1a\n", 8)))
						|| (word(ext, "jpg jpeg") && b.size() > 2 && uint8_t(b[0]) == 0xff
								&& uint8_t(b[1]) == 0xd8);
				if (ok && ext == "svg") {
					ok = bool(Rc<vg::VectorImage>::create(b));
				} else if (ok) {
					bitmap::ImageInfo info;
					ok = bitmap::getImageInfo(
								 BytesView(reinterpret_cast<const uint8_t *>(b.data()), b.size()),
								 info)
							&& info.width && info.height
							&& uint64_t(info.width) * info.height <= 16'777'216;
				}
				if (!ok) {
					fail("UIGEN_RESOURCE",
							"Expected a readable SVG/PNG/JPEG image within size limits");
				}
			}
		} else if (has(e, "src")) {
			fail("UIGEN_ATTRIBUTE", "Only images accept product src");
		}
		if (has(e, "for") && e.tag != "label") {
			fail("UIGEN_ATTRIBUTE", "for requires label");
		}
		if (has(e, "style")) {
			page.styles.emplace_back(StyleSource{copy(attr(e, "style")),
				e.attributeSources.find("style")->second, n});
		}
		if (e.kind == "number-field"
				&& ((!attr(e, "type").empty() && attr(e, "type") != "text")
						|| (!layout.empty() && !word(layout, "auto integer decimal")))) {
			fail("UIGEN_ATTRIBUTE",
					"Number-field requires text type and decimal/integer hints; other hinted "
					"drafts use TextInput");
		}
		if (e.kind == "button") {
			bool text = false, boxes = false;
			for (auto child : e.children) {
				auto &c = page.elements[child];
				text |= !trim(c.text).empty();
				boxes |= !c.tag.empty() && !phrasing(c.tag);
			}
			if (text && boxes) {
				fail("UIGEN_HTML",
						"Button uses either an inline run or explicit product children; wrap text "
						"in a text element");
			}
		}
		bool textContext = textTag(e.tag);
		for (auto child : e.children) {
			auto &c = page.elements[child];
			if (textContext && !c.tag.empty() && !phrasing(c.tag)) {
				fail("UIGEN_HTML", "Text runs permit only phrasing children");
			}
			if (e.kind == "text-view" && !c.tag.empty()) {
				fail("UIGEN_HTML", "Textarea permits only plain text");
			}
			if (panelTag(e.tag) && !c.text.empty() && !trim(c.text).empty()) {
				fail("UIGEN_HTML", "Significant container text requires an explicit text element");
			}
			if (e.tag == "select" && c.tag != "option") {
				fail("UIGEN_HTML", "Select children must be options");
			}
			if (e.tag == "option" && !c.tag.empty()) {
				fail("UIGEN_HTML", "Option content must be text");
			}
		}
		if (e.tag == "option"
				&& (e.parent == NoElement || page.elements[e.parent].tag != "select")) {
			fail("UIGEN_HTML", "Option requires select parent");
		}
		if (e.tag == "textarea" && has(e, "value") && !e.children.empty()) {
			fail("UIGEN_ATTRIBUTE", "Textarea cannot combine value and initial text");
		}
	}
	for (auto &e : page.elements) {
		if (has(e, "for")) {
			auto found = ids.find(attr(e, "for"));
			if (found == ids.end()
					|| (!fieldKind(page.elements[found->second].kind)
							&& !word(page.elements[found->second].kind, "checkbox select"))) {
				ctx.error("UIGEN_ID", "Label target is not an eligible field", e.source, page.id);
			}
		}
		if (e.tag == "select") {
			Map<String, bool> values;
			size_t selected = 0;
			bool initialFound = !has(e, "value");
			for (auto n : e.children) {
				auto &o = page.elements[n];
				if (!has(o, "value") || !values.emplace(copy(attr(o, "value")), true).second) {
					ctx.error("UIGEN_ATTRIBUTE", "Option requires a unique value", o.source,
							page.id);
				}
				if (has(o, "selected")) {
					++selected;
				}
				if (attr(o, "value") == attr(e, "value")) {
					initialFound = true;
				}
			}
			if (selected > 1 || (selected && has(e, "value")) || !initialFound
					|| e.children.empty()) {
				ctx.error("UIGEN_ATTRIBUTE", "Invalid select initial selection", e.source, page.id);
			}
		}
	}
}

static void graph(Context &ctx) {
	auto &project = ctx.result.project;
	Map<String, Vector<String>> origins;
	for (auto &p : project.pages) {
		if (p.kind == "page") {
			mapEntry(origins, p.id).emplace_back(p.id);
		}
	}
	bool changed = true;
	while (changed) {
		changed = false;
		for (auto &p : project.pages) {
			for (auto &nav : p.navigation) {
				if (nav.operation != "open-overlay") {
					continue;
				}
				if (mapEntry(origins, p.id).empty()) {
					bool found = false;
					for (auto &ordinary : project.pages) {
						if (ordinary.kind == "page") {
							for (auto &e : ordinary.elements) {
								if (attr(e, "id") == p.mount) {
									found = true;
								}
							}
						}
					}
					if (!found) {
						SourceSpan s;
						s.file = p.source;
						ctx.error("UIGEN_NAVIGATION",
								"Detached overlay mount does not exist in any ordinary page",
								move(s), p.id);
					}
				}
				for (auto &origin : mapEntry(origins, p.id)) {
					auto &dst = mapEntry(origins, nav.target);
					bool exists = false;
					for (auto &v : dst) {
						if (v == origin) {
							exists = true;
						}
					}
					if (!exists) {
						dst.emplace_back(origin);
						changed = true;
					}
				}
			}
		}
	}
	for (auto &p : project.pages) {
		if (p.kind != "overlay") {
			continue;
		}
		if (mapEntry(origins, p.id).empty()) {
			bool found = false;
			for (auto &ordinary : project.pages) {
				if (ordinary.kind == "page") {
					for (auto &e : ordinary.elements) {
						if (attr(e, "id") == p.mount) {
							found = true;
						}
					}
				}
			}
			if (!found) {
				SourceSpan s;
				s.file = p.source;
				ctx.error("UIGEN_NAVIGATION",
						"Detached overlay mount does not exist in any ordinary page", move(s),
						p.id);
			}
		}
		for (auto &origin : mapEntry(origins, p.id)) {
			for (auto &ordinary : project.pages) {
				if (ordinary.id == origin) {
					bool found = false;
					for (auto &e : ordinary.elements) {
						if (attr(e, "id") == p.mount && !e.tag.empty()) {
							found = true;
						}
					}
					if (!found) {
						SourceSpan s;
						s.file = p.source;
						ctx.error("UIGEN_NAVIGATION",
								"Overlay mount is missing in a reachable underlying page", move(s),
								p.id);
					}
				}
			}
		}
	}
	Map<String, bool> reached;
	reached.emplace(project.entry, true);
	reached.emplace(project.home, true);
	changed = true;
	while (changed) {
		changed = false;
		for (auto &p : project.pages) {
			if (reached.find(p.id) == reached.end()) {
				continue;
			}
			for (auto &nav : p.navigation) {
				if (word(nav.operation, "push replace open-overlay") && !nav.target.empty()
						&& reached.emplace(nav.target, true).second) {
					changed = true;
				}
			}
		}
	}
	for (auto &p : project.pages) {
		if (reached.find(p.id) == reached.end()) {
			project.unreachablePages.emplace_back(p.id);
		}
	}
}

} // namespace stappler::xenolith::ui::codegen::detail

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::codegen {

ValidationResult validate(SourceProvider &provider, StringView manifestPath) {
	detail::Context ctx{provider};
	size_t manifest;
	String clean;
	if (!pathJoin("", manifestPath, clean)) {
		SourceSpan s;
		s.file = copy(manifestPath);
		ctx.error("UIGEN_RESOURCE", "Invalid manifest path", move(s));
		return move(ctx.result);
	}
	if (ctx.load(clean, manifest) && detail::manifest(ctx, manifest)) {
		for (auto &page : ctx.result.project.pages) {
			size_t file;
			if (!ctx.load(page.source, file)) {
				continue;
			}
			if (detail::parseHtml(ctx, file, page)) {
				detail::validateElements(ctx, page);
				detail::validateCss(ctx, page);
			}
		}
		detail::graph(ctx);
	}
	sprt::stable_sort(ctx.result.diagnostics.begin(), ctx.result.diagnostics.end(),
			[](const Diagnostic &a, const Diagnostic &b) {
		if (a.source.file != b.source.file) {
			return a.source.file < b.source.file;
		}
		if (a.source.offset != b.source.offset) {
			return a.source.offset < b.source.offset;
		}
		return a.code < b.code;
	});
	if (!ctx.result.valid()) {
		ctx.result.project = Project();
	}
	return move(ctx.result);
}

Value writeDiagnostics(const ValidationResult &result) {
	Value list(Value::Type::ARRAY);
	for (auto &d : result.diagnostics) {
		Value v(Value::Type::DICTIONARY);
		v.setString(d.code, "code");
		v.setString("error", "severity");
		v.setString(d.message, "message");
		v.setString(d.source.file, "file");
		v.setInteger(d.source.line, "line");
		v.setInteger(d.source.column, "column");
		v.setInteger(d.source.offset, "offset");
		v.setInteger(d.source.length, "length");
		if (!d.page.empty()) {
			v.setString(d.page, "page");
		}
		if (!d.element.empty()) {
			v.setString(d.element, "element");
		}
		list.addValue(move(v));
	}
	return list;
}

} // namespace stappler::xenolith::ui::codegen
