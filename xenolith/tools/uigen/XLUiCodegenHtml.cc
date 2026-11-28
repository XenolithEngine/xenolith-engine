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

struct LexTag {
	Element element;
	size_t nameOffset = 0;
	bool isVoid = false;
};
static bool voidTag(StringView s) {
	return word(s, "meta link img input br hr base area embed param source track wbr col");
}

static bool scanHtml(Context &ctx, size_t file, Vector<LexTag> &tags) {
	StringView s(ctx.sources[file].text);
	size_t pos = 0;
	Vector<String> stack;
	bool doctype = false;
	auto fail = [&](StringView message) {
		ctx.error("UIGEN_HTML", message, ctx.span(file, pos));
		return false;
	};
	while (pos < s.size()) {
		if (s[pos] != '<') {
			if (stack.empty() && !space(s[pos])) {
				return fail("Text outside document root");
			}
			++pos;
			continue;
		}
		if (s.sub(pos).starts_with("<!--")) {
			auto end = s.find("-->", pos + 4);
			if (end == maxOf<size_t>()) {
				return fail("Unterminated comment");
			}
			pos = end + 3;
			continue;
		}
		if (s.sub(pos).starts_with("<!doctype html>")) {
			if (doctype || !tags.empty()) {
				return fail("Misplaced or duplicate doctype");
			}
			doctype = true;
			pos += 15;
			continue;
		}
		size_t start = pos++;
		bool close = pos < s.size() && s[pos] == '/';
		if (close) {
			++pos;
		}
		size_t name = pos;
		while (pos < s.size() && ident(s[pos])) { ++pos; }
		if (pos == name) {
			return fail("Expected an HTML tag");
		}
		auto tag = s.sub(name, pos - name);
		for (char c : tag) {
			if (c >= 'A' && c <= 'Z') {
				return fail("Profile tags must use lowercase spelling");
			}
		}
		if (close) {
			while (pos < s.size() && space(s[pos])) { ++pos; }
			if (pos == s.size() || s[pos++] != '>' || stack.empty() || stack.back() != tag) {
				return fail("Mismatched or implicit closing tag");
			}
			stack.pop_back();
			continue;
		}
		LexTag lex;
		lex.nameOffset = name;
		lex.isVoid = voidTag(tag);
		lex.element.tag = copy(tag);
		lex.element.source = ctx.span(file, start);
		bool self = false;
		while (pos < s.size()) {
			bool separated = space(s[pos]);
			while (pos < s.size() && space(s[pos])) { ++pos; }
			if (pos == s.size()) {
				break;
			}
			if (s[pos] == '>') {
				++pos;
				break;
			}
			if (s[pos] == '/' && pos + 1 < s.size() && s[pos + 1] == '>') {
				self = true;
				pos += 2;
				break;
			}
			if (!separated) {
				return fail("Attributes must be separated by whitespace");
			}
			size_t a = pos;
			while (pos < s.size() && (ident(s[pos]) || s[pos] == ':')) { ++pos; }
			if (pos == a) {
				return fail("Invalid attribute name");
			}
			auto key = copy(s.sub(a, pos - a));
			for (char c : key) {
				if (c >= 'A' && c <= 'Z') {
					return fail("Profile attributes must use lowercase spelling");
				}
			}
			if (lex.element.attributes.find(key) != lex.element.attributes.end()) {
				return fail("Duplicate attribute");
			}
			auto keyEnd = pos;
			while (pos < s.size() && space(s[pos])) { ++pos; }
			String value;
			if (pos < s.size() && s[pos] == '=') {
				++pos;
				while (pos < s.size() && space(s[pos])) { ++pos; }
				if (pos == s.size()) {
					return fail("Missing attribute value");
				}
				char quote = s[pos];
				if (quote == '\'' || quote == '"') {
					size_t v = ++pos;
					while (pos < s.size() && s[pos] != quote) { ++pos; }
					if (pos == s.size()) {
						return fail("Unterminated attribute value");
					}
					value = copy(s.sub(v, pos - v));
					++pos;
				} else {
					size_t v = pos;
					while (pos < s.size() && !space(s[pos]) && s[pos] != '>') {
						if (word(s.sub(pos, 1), "\" ' < = `")) {
							return fail("Invalid unquoted attribute");
						}
						++pos;
					}
					if (pos == v) {
						return fail("Empty unquoted attribute");
					}
					value = copy(s.sub(v, pos - v));
				}
			} else {
				pos = keyEnd;
			}
			lex.element.attributes.emplace(key, move(value));
			lex.element.attributeSources.emplace(key, ctx.span(file, a, pos - a));
		}
		if (!pos || s[pos - 1] != '>') {
			return fail("Unterminated opening tag");
		}
		if (self && !lex.isVoid) {
			return fail("Only HTML void tags may be self-closing");
		}
		lex.element.source.length = pos - start;
		tags.emplace_back(move(lex));
		if (tags.size() > 100'000 || stack.size() >= 128) {
			return fail("HTML element/depth limit exceeded");
		}
		if (!tags.back().isVoid) {
			stack.emplace_back(copy(tag));
			if (word(tag, "style script textarea title")) {
				auto end = s.find(StringView(toString("</", tag, '>')), pos);
				if (end == maxOf<size_t>()) {
					return fail("Unterminated raw text element");
				}
				pos = end;
			}
		}
	}
	return stack.empty() ? true : fail("Missing closing tag");
}

struct HtmlReader {
	using Tag = html::Tag<StringViewUtf8>;
	Context &ctx;
	size_t file;
	Vector<LexTag> &lex;
	Vector<Element> elements;
	Vector<size_t> stack;
	size_t next = 0;
	size_t current = 0;
	void onBeginTag(html::Parser<HtmlReader> &, Tag &tag) {
		auto &l = lex[next++];
		tag.setClosable(!l.isVoid);
		current = elements.size();
		if (!stack.empty()) {
			l.element.parent = stack.back();
			elements[stack.back()].children.emplace_back(current);
		}
		elements.emplace_back(move(l.element));
	}
	void onReadAttributeValue(html::Parser<HtmlReader> &parser, StringViewUtf8 &value) {
		auto &s = parser.current;
		while (!s.empty() && space(s[0])) { ++s; }
		if (!s.is('=')) {
			value.clear();
			return;
		}
		++s;
		while (!s.empty() && space(s[0])) { ++s; }
		char quote = s.is('\'') || s.is('"') ? s[0] : 0;
		if (quote) {
			++s;
		}
		auto begin = s.data();
		while (!s.empty() && (quote ? !s.is(quote) : (!space(s[0]) && !s.is('>')))) { ++s; }
		value = StringViewUtf8(begin, s.data() - begin);
		if (quote && !s.empty()) {
			++s;
		}
		while (!s.empty() && space(s[0])) { ++s; }
	}
	void onPushTag(html::Parser<HtmlReader> &, Tag &) { stack.emplace_back(current); }
	void onPopTag(html::Parser<HtmlReader> &, Tag &) { stack.pop_back(); }
	bool shouldParseTag(html::Parser<HtmlReader> &, Tag &tag) {
		return !word(tag.name, "style script textarea title");
	}
	void onTagContent(html::Parser<HtmlReader> &, Tag &, StringViewUtf8 &text) {
		if (stack.empty()) {
			return;
		}
		Element e;
		e.text = String(text.data(), text.size());
		e.parent = stack.back();
		e.source = ctx.span(file, text.data() - ctx.sources[file].text.data(), text.size());
		elements[stack.back()].children.emplace_back(elements.size());
		elements.emplace_back(move(e));
	}
};

static bool textTag(StringView tag) {
	return word(tag, "span p h1 h2 h3 h4 h5 h6 label strong em small code pre");
}
static bool phrasing(StringView tag) { return word(tag, "span strong em small code br"); }
static bool panelTag(StringView tag) {
	return word(tag, "div main section article header footer nav aside form html body");
}
static bool fieldKind(StringView kind) { return word(kind, "text-input text-view number-field"); }

static void cleanElement(Context &ctx, size_t file, const Vector<Element> &raw, size_t n,
		Page &page, size_t parent, bool preserve = false, bool inlineRun = false) {
	auto source = raw[n];
	if (has(source, "data-xl-annotation")) {
		if (!attr(source, "data-xl-annotation").empty()) {
			ctx.error("UIGEN_ATTRIBUTE", "Annotation marker must be boolean", source.source,
					page.id);
		}
		return;
	}
	if (source.tag.empty()) {
		String decoded;
		if (!decode(ctx, file, source.source.offset, source.text, decoded)) {
			return;
		}
		if (!preserve) {
			String collapsed;
			bool wasSpace = false;
			for (char c : decoded) {
				if (space(c)) {
					if (!wasSpace) {
						collapsed += ' ';
					}
					wasSpace = true;
				} else {
					collapsed += c;
					wasSpace = false;
				}
			}
			decoded = move(collapsed);
			if (!inlineRun && trim(decoded).empty()) {
				return;
			}
		}
		if (decoded.empty()) {
			return;
		}
		source.text = move(decoded);
	} else {
		for (auto &a : source.attributes) {
			String decoded;
			if (decode(ctx, file, source.attributeSources.find(a.first)->second.offset, a.second,
						decoded)) {
				a.second = move(decoded);
			}
		}
		if (panelTag(source.tag)) {
			source.kind = "panel";
		} else if (textTag(source.tag)) {
			source.kind = "text";
		} else if (word(source.tag, "a button")) {
			source.kind = "button";
		} else if (source.tag == "img") {
			source.kind = "image";
		} else if (source.tag == "input") {
			source.kind = attr(source, "type") == "checkbox" ? "checkbox" : "text-input";
		} else if (source.tag == "textarea") {
			source.kind = "text-view";
		} else if (source.tag == "select") {
			source.kind = "select";
		} else if (!word(source.tag, "option br")) {
			ctx.error("UIGEN_WIDGET", "Unsupported product tag", source.source, page.id,
					attr(source, "id"));
		}
		if (has(source, "data-xl-widget")) {
			source.kind = copy(attr(source, "data-xl-widget"));
		}
	}
	size_t out = page.elements.size();
	auto children = source.children;
	source.children.clear();
	source.parent = parent;
	page.elements.emplace_back(move(source));
	if (parent != NoElement) {
		page.elements[parent].children.emplace_back(out);
	}
	auto tag = page.elements[out].tag;
	bool pre = preserve || tag == "pre" || tag == "textarea";
	bool run = inlineRun || textTag(tag) || word(tag, "button a textarea option");
	for (auto child : children) { cleanElement(ctx, file, raw, child, page, out, pre, run); }
	if (word(tag, "pre textarea") && !page.elements[out].children.empty()) {
		auto &text = page.elements[page.elements[out].children.front()].text;
		if (!text.empty() && text.front() == '\n') {
			text.erase(0, 1);
		}
	}
}

static bool inlineRange(const Page &page, size_t n) {
	auto &e = page.elements[n];
	if (word(e.tag, "br option")) {
		return true;
	}
	if (e.parent == NoElement) {
		return false;
	}
	auto &parent = page.elements[e.parent];
	if (textTag(parent.tag)) {
		return true;
	}
	if (word(parent.tag, "a button")) {
		for (auto child : parent.children) {
			if (!page.elements[child].tag.empty() && !phrasing(page.elements[child].tag)) {
				return false;
			}
		}
		return true;
	}
	return false;
}

static void normalizeRun(Page &page, size_t n, bool &seen, bool &lastSpace, size_t &lastText) {
	auto &e = page.elements[n];
	if (e.tag == "br") {
		if (lastText != NoElement && lastSpace && !page.elements[lastText].text.empty()) {
			page.elements[lastText].text.pop_back();
		}
		seen = false;
		lastSpace = false;
		lastText = NoElement;
		return;
	}
	if (e.tag.empty()) {
		String out;
		for (char c : e.text) {
			if (space(c)) {
				if (seen && !lastSpace) {
					out += ' ';
					lastSpace = true;
				}
			} else {
				out += c;
				lastSpace = false;
				seen = true;
			}
		}
		e.text = move(out);
		if (!e.text.empty()) {
			lastText = n;
		}
	} else {
		for (auto child : e.children) { normalizeRun(page, child, seen, lastSpace, lastText); }
	}
}
static void normalizeRuns(Page &page) {
	for (size_t n = 0; n < page.elements.size(); ++n) {
		auto &e = page.elements[n];
		if (!(textTag(e.tag) || word(e.tag, "button a option")) || e.tag == "pre") {
			continue;
		}
		bool within = false;
		for (size_t p = e.parent; p != NoElement; p = page.elements[p].parent) {
			if (textTag(page.elements[p].tag)
					|| word(page.elements[p].tag, "button a pre textarea")) {
				within = true;
				break;
			}
		}
		if (within) {
			continue;
		}
		bool onlyInline = true;
		for (auto child : e.children) {
			if (!page.elements[child].tag.empty() && !phrasing(page.elements[child].tag)) {
				onlyInline = false;
			}
		}
		if (!onlyInline) {
			for (auto child : e.children) {
				if (page.elements[child].tag.empty() && trim(page.elements[child].text).empty()) {
					page.elements[child].text.clear();
				}
			}
			continue;
		}
		bool seen = false, lastSpace = false;
		size_t lastText = NoElement;
		normalizeRun(page, n, seen, lastSpace, lastText);
		if (lastText != NoElement && lastSpace && !page.elements[lastText].text.empty()) {
			page.elements[lastText].text.pop_back();
		}
	}
}

static bool parseHtml(Context &ctx, size_t file, Page &page) {
	Vector<LexTag> lex;
	if (!scanHtml(ctx, file, lex)) {
		return false;
	}
	HtmlReader reader{ctx, file, lex};
	html::Parser<HtmlReader> parser(reader);
	parser.parse(StringViewUtf8(ctx.sources[file].text), html::ParserFlags::Relaxed);
	if (reader.next != lex.size()) {
		ctx.error("UIGEN_HTML",
				toString("HTML parser and strict scanner disagree: ", reader.next, " vs ",
						lex.size()),
				ctx.span(file));
		return false;
	}
	auto &raw = reader.elements;
	size_t htmlNode = NoElement, head = NoElement, body = NoElement, root = NoElement;
	for (size_t i = 0; i < raw.size(); ++i) {
		auto &e = raw[i];
		if (e.parent == NoElement && e.tag == "html" && htmlNode == NoElement) {
			htmlNode = i;
		} else if (e.parent == NoElement && !e.tag.empty()) {
			ctx.error("UIGEN_HTML", "Expected one html document root", e.source);
		}
		if (e.parent == htmlNode && e.tag == "head" && head == NoElement) {
			head = i;
		} else if (e.parent == htmlNode && e.tag == "body" && body == NoElement) {
			body = i;
		}
	}
	if (htmlNode == NoElement || head == NoElement || body == NoElement) {
		ctx.error("UIGEN_HTML", "Document requires html, head and body", ctx.span(file));
		return false;
	}
	for (auto c : raw[htmlNode].children) {
		if (c != head && c != body && (!raw[c].tag.empty() || !trim(raw[c].text).empty())) {
			ctx.error("UIGEN_HTML", "Only head and body belong under html", raw[c].source);
		}
	}
	for (auto c : raw[body].children) {
		auto &e = raw[c];
		if (has(e, "data-xl-annotation") || (e.tag.empty() && trim(e.text).empty())) {
			if (!attr(e, "data-xl-annotation").empty()) {
				ctx.error("UIGEN_ATTRIBUTE", "Annotation marker must be boolean", e.source);
			}
			continue;
		}
		if (has(e, "data-xl-root") && root == NoElement) {
			root = c;
		} else {
			ctx.error("UIGEN_HTML", "Body requires one product root and annotation siblings",
					e.source);
		}
	}
	if (root == NoElement || attr(raw[root], "id").empty()
			|| !attr(raw[root], "data-xl-root").empty()) {
		ctx.error("UIGEN_HTML", "Product root requires id and boolean data-xl-root",
				ctx.span(file));
		return false;
	}
	for (auto c : raw[head].children) {
		auto &e = raw[c];
		if (has(e, "data-xl-annotation")) {
			if (!attr(e, "data-xl-annotation").empty()) {
				ctx.error("UIGEN_ATTRIBUTE", "Annotation marker must be boolean", e.source);
			}
			continue;
		}
		if (has(e, "data-xl-review")) {
			if (!word(e.tag, "link style script") || !attr(e, "data-xl-review").empty()) {
				ctx.error("UIGEN_ATTRIBUTE", "Invalid review marker", e.source);
			}
			continue;
		}
		StringView allowed = e.tag == "meta" ? StringView("charset name content")
				: e.tag == "link"			 ? StringView("rel href type")
				: e.tag == "style"			 ? StringView("type")
											 : StringView();
		for (auto &a : e.attributes) {
			if (!word(a.first, allowed) && !StringView(a.first).starts_with("aria-")
					&& !(StringView(a.first).starts_with("data-")
							&& !StringView(a.first).starts_with("data-xl-"))) {
				ctx.error("UIGEN_ATTRIBUTE", "Unsupported product head attribute", e.source);
			}
		}
		if ((e.tag == "style" || e.tag == "link") && has(e, "type")
				&& attr(e, "type") != "text/css") {
			ctx.error("UIGEN_ATTRIBUTE", "Product styles require text/css", e.source);
		}
		if (e.tag == "meta"
				&& (has(e, "http-equiv") || (has(e, "charset") && attr(e, "charset") != "utf-8"))) {
			ctx.error("UIGEN_HTML", "Meta must not change navigation or source encoding", e.source);
		}
		if (e.tag == "title") {
			for (auto t : e.children) {
				String decoded;
				decode(ctx, file, raw[t].source.offset, raw[t].text, decoded);
				page.title += decoded;
			}
		} else if (e.tag == "link" && attr(e, "rel") == "stylesheet") {
			String path, ref;
			decode(ctx, file, e.source.offset, attr(e, "href"), ref);
			if (ctx.reference(page.source, ref, path, e.source)) {
				size_t css;
				if (ctx.load(path, css)) {
					page.styles.emplace_back(StyleSource{ctx.sources[css].text,
						ctx.span(css, 0, ctx.sources[css].text.size()), NoElement});
				}
			}
		} else if (e.tag == "style") {
			for (auto t : e.children) {
				page.styles.emplace_back(StyleSource{raw[t].text, raw[t].source, NoElement});
			}
		} else if (!word(e.tag, "meta") && !(e.tag.empty() && trim(e.text).empty())) {
			ctx.error("UIGEN_HTML", "Unsupported head content or product script", e.source);
		}
	}
	Element html = raw[htmlNode];
	html.children.clear();
	html.parent = NoElement;
	html.kind = "panel";
	Element metadata;
	metadata.tag = "head";
	metadata.kind = "metadata";
	metadata.parent = 0;
	metadata.source = raw[head].source;
	Element b = raw[body];
	b.children.clear();
	b.parent = 0;
	b.kind = "panel";
	for (auto element : {&html, &b}) {
		for (auto &a : element->attributes) {
			String decoded;
			if (decode(ctx, file, element->attributeSources.find(a.first)->second.offset, a.second,
						decoded)) {
				a.second = move(decoded);
			}
		}
	}
	page.elements.emplace_back(move(html));
	page.elements.emplace_back(move(metadata));
	page.elements.emplace_back(move(b));
	page.elements[0].children.emplace_back(1);
	page.elements[0].children.emplace_back(2);
	page.root = page.elements.size();
	cleanElement(ctx, file, raw, root, page, 2);
	normalizeRuns(page);
	return true;
}

} // namespace stappler::xenolith::ui::codegen::detail
