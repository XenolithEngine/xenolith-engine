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

struct Declaration {
	String name;
	String value;
	String selector;
	SourceSpan source;
	size_t element = NoElement;
};
static bool textProperty(StringView p) {
	return word(p,
			"color font-size font-weight font-style font-stretch font-family font-variant "
			"text-align text-transform text-decoration white-space hyphens vertical-align "
			"line-height opacity");
}
static bool supportedProperty(StringView p) {
	return textProperty(p)
			|| word(p,
					"width height min-width min-height max-width max-height padding padding-top "
					"padding-right padding-bottom padding-left margin margin-top margin-right "
					"margin-bottom margin-left flex flex-direction flex-wrap flex-grow flex-shrink "
					"flex-basis justify-content align-items align-content align-self gap row-gap "
					"column-gap order grid-template-columns grid-template-rows grid-auto-columns "
					"grid-auto-rows grid-auto-flow grid-column-start grid-column-end "
					"grid-row-start grid-row-end justify-items justify-self background-color "
					"border-radius border-top-left-radius border-top-right-radius "
					"border-bottom-left-radius border-bottom-right-radius outline outline-color "
					"outline-width outline-style display visibility position top right bottom left "
					"overflow overflow-x overflow-y -xl-z-order -xl-anchor-point -xl-position");
}

struct CssReader {
	Context &ctx;
	Page &page;
	const StyleSource &style;
	Vector<Declaration> &out;
	String text;
	size_t pos = 0;
	SourceSpan span(size_t start, size_t length = 0) {
		if (style.element != NoElement) {
			return style.source;
		}
		for (size_t file = 0; file < ctx.sources.size(); ++file) {
			if (ctx.sources[file].path == style.source.file) {
				return ctx.span(file, style.source.offset + start, length);
			}
		}
		return style.source;
	}
	void error(StringView message, size_t at) {
		ctx.error("UIGEN_CSS", message, span(at), page.id);
	}
	bool prepare() {
		text = style.text;
		for (size_t i = 0; i < text.size(); ++i) {
			if (text[i] == '\'' || text[i] == '"') {
				char q = text[i++];
				while (i < text.size() && text[i] != q) {
					if (text[i] == '\\') {
						++i;
					}
					++i;
				}
				if (i == text.size()) {
					error("Unterminated CSS string", i);
					return false;
				}
			} else if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '*') {
				auto end = StringView(text).find("*/", i + 2);
				if (end == maxOf<size_t>()) {
					error("Unterminated CSS comment", i);
					return false;
				}
				for (size_t k = i; k < end + 2; ++k) {
					if (text[k] != '\n') {
						text[k] = ' ';
					}
				}
				i = end + 1;
			}
		}
		return true;
	}
	void ws() {
		while (pos < text.size() && space(text[pos])) { ++pos; }
	}
	bool until(StringView ends, StringView &part) {
		size_t begin = pos;
		Vector<char> nesting;
		char quote = 0;
		for (; pos < text.size(); ++pos) {
			char c = text[pos];
			if (quote) {
				if (c == '\\') {
					++pos;
				} else if (c == quote) {
					quote = 0;
				}
				continue;
			}
			if (c == '\'' || c == '"') {
				quote = c;
				continue;
			}
			if (c == '(' || c == '[') {
				nesting.emplace_back(c);
			} else if (c == ')' || c == ']') {
				if (nesting.empty() || (c == ')' ? nesting.back() != '(' : nesting.back() != '[')) {
					error("Unbalanced CSS delimiter", pos);
					return false;
				}
				nesting.pop_back();
			} else if (nesting.empty() && ends.find(c) != maxOf<size_t>()) {
				break;
			}
		}
		if (quote || !nesting.empty()) {
			error("Unterminated CSS value", begin);
			return false;
		}
		part = trim(StringView(text).sub(begin, pos - begin));
		return true;
	}
	bool declarations(StringView selector, bool block) {
		Map<String, uint8_t> families;
		while (pos < text.size()) {
			ws();
			if (pos == text.size()) {
				break;
			}
			if (text[pos] == '}') {
				if (!block) {
					error("Unexpected CSS closing brace", pos);
					return false;
				}
				++pos;
				return true;
			}
			if (text[pos] == ';') {
				++pos;
				continue;
			}
			size_t start = pos;
			StringView name;
			if (!until(":;{}", name) || pos == text.size() || text[pos] != ':' || name.empty()) {
				error("Expected CSS declaration", start);
				return false;
			}
			++pos;
			StringView value;
			if (!until(";{}", value) || value.empty() || (pos < text.size() && text[pos] == '{')) {
				error("Invalid CSS value", start);
				return false;
			}
			if (value.ends_with("!important")) {
				error("Important declarations are outside profile 1", start);
				return false;
			}
			for (char c : name) {
				if (!ident(c)) {
					error("Invalid CSS property name", start);
					return false;
				}
			}
			if (!name.starts_with("--")) {
				auto family = name;
				for (auto prefix :
						{StringView("padding"), StringView("margin"), StringView("outline")}) {
					if (name.starts_with(prefix)) {
						family = prefix;
					}
				}
				if (word(name, "flex flex-grow flex-shrink flex-basis")) {
					family = "flex";
				}
				if (word(name, "gap row-gap column-gap")) {
					family = "gap";
				}
				if (word(name, "overflow overflow-x overflow-y")) {
					family = "overflow";
				}
				if (name == "border-radius"
						|| (name.starts_with("border-") && name.ends_with("radius"))) {
					family = "radius";
				}
				auto entry = families.emplace(copy(family), uint8_t(0)).first;
				entry->second |= value.find("var(") == maxOf<size_t>() ? 1 : 2;
				if (entry->second == 3) {
					error("Mixed variable/literal declarations in one property family need "
						  "separate rules",
							start);
					return false;
				}
			}
			out.emplace_back(Declaration{copy(name), copy(value), copy(selector),
				span(start, pos - start), style.element});
			if (value.size() > 65'536 || out.size() > 100'000) {
				error("CSS declaration limit exceeded", start);
				return false;
			}
			if (pos < text.size() && text[pos] == ';') {
				++pos;
			}
		}
		if (block) {
			error("Missing CSS closing brace", pos);
			return false;
		}
		return true;
	}
	bool media(StringView query, size_t offset) {
		bool valid = true;
		document::StyleContainer::splitSelectorList(query, [&](StringView branch) {
			branch = trim(branch);
			if (branch.empty()) {
				valid = false;
				return;
			}
			if (branch.starts_with("not ")) {
				branch += 4;
			} else if (branch.starts_with("only ")) {
				branch += 5;
			}
			branch = trim(branch);
			if (!branch.empty() && branch.front() != '(') {
				size_t n = 0;
				while (n < branch.size() && ident(branch[n])) { ++n; }
				if (!word(branch.sub(0, n), "all screen print")) {
					valid = false;
					return;
				}
				branch = trim(branch.sub(n));
				if (branch.empty()) {
					return;
				}
				if (!branch.starts_with("and ")) {
					valid = false;
					return;
				}
				branch = trim(branch.sub(4));
			}
			while (!branch.empty()) {
				if (branch.front() != '(') {
					valid = false;
					break;
				}
				auto end = branch.find(')');
				if (end == maxOf<size_t>()) {
					valid = false;
					break;
				}
				auto pair = branch.sub(1, end - 1);
				auto colon = pair.find(':');
				if (colon == maxOf<size_t>()) {
					valid = false;
					break;
				}
				auto name = trim(pair.sub(0, colon));
				auto value = trim(pair.sub(colon + 1));
				if (
						!word(name,
								"width min-width max-width height min-height max-height " "orientat" "i" "o" "n" " " "r" "e" "s" "o" "l" "u" "t" "i" "o" "n" " " "m" "i" "n" "-" "r" "e" "s" "o" "l" "u" "t" "i" "o" "n" " " "m" "a" "x" "-" "r" "e" "s" "o" "l" "u" "t" "i" "o" "n" " " "aspect-ratio " "min-aspect-ratio max-aspect-ratio " "prefers-color-scheme pointer hover " "platform")) {
					valid = false;
					break;
				}
				size_t count = 0;
				document::StyleContainer::readCssParameter(name, value,
						[&](document::StyleParameter &&) {
					++count;
					return true;
				}, [&](StringView) { return document::StringId(0); });
				if (!count) {
					valid = false;
					break;
				}
				branch = trim(branch.sub(end + 1));
				if (branch.empty()) {
					break;
				}
				if (!branch.starts_with("and ")) {
					valid = false;
					break;
				}
				branch = trim(branch.sub(4));
				if (branch.empty()) {
					valid = false;
				}
			}
		});
		if (!valid || query.empty()) {
			error("Unsupported or invalid media query", offset);
			return false;
		}
		return true;
	}
	bool rules(bool nested = false, size_t depth = 0) {
		if (depth > 32) {
			error("CSS nesting limit exceeded", pos);
			return false;
		}
		while (pos < text.size()) {
			ws();
			if (pos == text.size()) {
				break;
			}
			if (text[pos] == '}') {
				if (!nested) {
					error("Unexpected CSS closing brace", pos);
					return false;
				}
				++pos;
				return true;
			}
			size_t start = pos;
			StringView selector;
			if (!until("{};", selector) || pos == text.size() || text[pos] != '{'
					|| selector.empty()) {
				error("Expected CSS rule", start);
				return false;
			}
			++pos;
			if (selector.starts_with("@media ")) {
				if (!media(trim(selector.sub(7)), start) || !rules(true, depth + 1)) {
					return false;
				}
			} else if (selector.front() == '@') {
				error("Unsupported CSS at-rule", start);
				return false;
			} else {
				bool ok = true;
				document::StyleContainer::splitSelectorList(selector, [&](StringView sel) {
					document::StyleContainer::ComplexSelector parsed;
					if (!document::StyleContainer::parseSelector(trim(sel), parsed)) {
						ok = false;
					}
					for (auto &c : parsed.compounds) {
						if (word(c.tag, "head title meta style link script")) {
							ok = false;
						}
					}
				});
				if (!ok) {
					error("Unsupported or invalid selector", start);
					return false;
				}
				if (!declarations(selector, true)) {
					return false;
				}
			}
		}
		if (nested) {
			error("Missing media closing brace", pos);
			return false;
		}
		return true;
	}
};

struct SourceAccess {
	const Page &page;
	bool valid(size_t n) const { return n != NoElement; }
	size_t parent(size_t n) const { return page.elements[n].parent; }
	size_t prevSibling(size_t n) const {
		auto p = parent(n);
		if (!valid(p)) {
			return NoElement;
		}
		size_t previous = NoElement;
		for (auto child : page.elements[p].children) {
			if (child == n) {
				return previous;
			}
			if (!page.elements[child].tag.empty()) {
				previous = child;
			}
		}
		return NoElement;
	}
	bool isRoot(size_t n) const { return n == 0; }
	bool isEmpty(size_t n) const {
		for (auto c : page.elements[n].children) {
			if (!page.elements[c].tag.empty() || !page.elements[c].text.empty()) {
				return false;
			}
		}
		return true;
	}
	bool siblingIndex(size_t n, bool type, uint32_t &index, uint32_t &total) const {
		if (n == 0) {
			index = total = 1;
			return true;
		}
		auto p = parent(n);
		if (!valid(p)) {
			return false;
		}
		index = total = 0;
		for (auto c : page.elements[p].children) {
			if (page.elements[c].tag.empty()
					|| (type && page.elements[c].tag != page.elements[n].tag)) {
				continue;
			}
			++total;
			if (c == n) {
				index = total;
			}
		}
		return index != 0;
	}
	template <class T>
	bool identity(const T &c, size_t n) const {
		auto &e = page.elements[n];
		if (e.tag.empty() || e.kind == "metadata") {
			return false;
		}
		if (!c.tag.empty() && c.tag != e.tag) {
			return false;
		}
		if (!c.id.empty() && c.id != attr(e, "id")) {
			return false;
		}
		for (auto &cl : c.classes) {
			if (!word(cl, attr(e, "class"))) {
				return false;
			}
		}
		return true;
	}
	bool matchCompound(size_t n, const document::StyleContainer::CompoundSelector &c) const {
		if (!identity(c, n)) {
			return false;
		}
		for (auto &neg : c.negations) {
			if (!neg.pseudoRequire && !neg.pseudoForbid && identity(neg, n)) {
				return false;
			}
		}
		for (auto &any : c.anyOf) {
			bool found = false;
			for (auto &opt : any.options) {
				if (identity(opt, n)) {
					found = true;
				}
			}
			if (!found) {
				return false;
			}
		}
		return true;
	}
};

static void checkCssValue(Context &ctx, Page &page, const Declaration &d, StringView value) {
	auto fail = [&](StringView message) { ctx.error("UIGEN_CSS", message, d.source, page.id); };
	if (value.find("url(") != maxOf<size_t>() || value.find('!') != maxOf<size_t>()) {
		fail("URL and invalid priority values are outside the product CSS profile");
		return;
	}
	if (d.name == "position" && !word(value, "absolute static inherit initial unset")) {
		fail("Only absolute positioning is supported");
		return;
	}
	if (d.name == "display" && !word(value, "flex grid none inherit initial unset")) {
		fail("Only flex/grid/none display is supported");
		return;
	}
	if (StringView(d.name).starts_with("padding") && value.find('%') != maxOf<size_t>()) {
		fail("Percentage padding is outside profile 1");
		return;
	}
	bool singleMetric = word(d.name,
								"width height min-width min-height max-width max-height top right "
								"bottom left flex-basis gap row-gap column-gap line-height")
			|| (StringView(d.name).starts_with("padding-")
					|| StringView(d.name).starts_with("margin-"))
			|| (StringView(d.name).starts_with("border-") && d.name != "border-radius");
	bool metricList = word(d.name, "padding margin border-radius");
	if ((singleMetric || metricList)
			&& !(word(d.name, "gap row-gap column-gap") && value == "normal")) {
		StringViewUtf8 remaining(value);
		size_t count = 0;
		while (!remaining.empty()) {
			document::Metric metric;
			if (!document::parser::readStyleMetric(remaining, metric, false,
						d.name == "line-height")) {
				fail("Invalid metric or unsupported mixed-unit expression");
				return;
			}
			++count;
			remaining.skipChars<StringViewUtf8::WhiteSpace>();
			if (count >= (d.name == "gap" ? 2u : metricList ? 4u : 1u)) {
				break;
			}
		}
		if (!remaining.empty() || !count) {
			fail("Unexpected trailing metric input");
			return;
		}
	}
	if (d.name == "color") {
		document::Color4B color;
		if (readColor(value, color) && color.a != 255) {
			fail(
					"Translucent text color is not applied independently of node opacity; use "
					"opacity " "on a text element");
			return;
		}
	}
	if (word(value, "inherit initial unset") && !(d.name == "flex" && value == "initial")) {
		fail("CSS-wide reset keywords are not applied by the native parser");
		return;
	}
	{
		size_t count = 0;
		document::StyleContainer::readCssParameter(d.name, value, [&](document::StyleParameter &&) {
			++count;
			return true;
		}, [&](StringView) { return document::StringId(0); });
		if (!count) {
			fail("CSS value is rejected by the engine parser");
			return;
		}
	}
}

static bool zeroMetrics(StringView value) {
	StringViewUtf8 input(value.data(), value.size());
	while (!input.empty()) {
		document::Metric metric;
		if (!document::parser::readStyleMetric(input, metric, false, false) || metric.isAuto()
				|| metric.value != 0.0f) {
			return false;
		}
		input.skipChars<StringViewUtf8::WhiteSpace>();
	}
	return true;
}

static void validateCss(Context &ctx, Page &page) {
	auto pool = memory::pool::create((memory::pool_t *)nullptr);
	memory::perform([&] {
		Vector<Declaration> declarations;
		for (auto &style : page.styles) {
			CssReader r{ctx, page, style, declarations};
			if (r.prepare()) {
				if (style.element == NoElement) {
					r.rules();
				} else {
					r.declarations("", false);
				}
			}
		}
		Map<String, Vector<String>> variables;
		Map<Pair<size_t, int64_t>, size_t> paintOrders;
		Vector<bool> grid(page.elements.size(), false), absolute(page.elements.size(), false);
		Vector<Pair<size_t, const Declaration *>> gridPercent, absoluteMargins;
		for (auto &d : declarations) {
			if (StringView(d.name).starts_with("--")) {
				mapEntry(variables, d.name).emplace_back(d.value);
			}
		}
		for (auto &d : declarations) {
			if (StringView(d.name).starts_with("--")) {
				continue;
			}
			if (!supportedProperty(d.name)) {
				ctx.error("UIGEN_CSS", "Property is not applied by the profile-1 adapter", d.source,
						page.id);
				continue;
			}
			Vector<String> candidates{d.value};
			for (size_t depth = 0; depth < 16; ++depth) {
				Vector<String> expanded;
				bool pending = false;
				for (auto &candidate : candidates) {
					auto at = StringView(candidate).find("var(");
					if (at == maxOf<size_t>()) {
						expanded.emplace_back(move(candidate));
						continue;
					}
					pending = true;
					size_t end = at + 4;
					unsigned nesting = 1;
					for (; end < candidate.size() && nesting; ++end) {
						if (candidate[end] == '(') {
							++nesting;
						} else if (candidate[end] == ')') {
							--nesting;
						}
					}
					if (nesting) {
						ctx.error("UIGEN_CSS", "Invalid var()", d.source, page.id);
						continue;
					}
					auto body = StringView(candidate).sub(at + 4, end - at - 5);
					auto comma = body.find(',');
					auto name = trim(body.sub(0, comma));
					auto found = variables.find(name);
					Vector<String> choices;
					if (!name.starts_with("--") || name.size() < 3) {
						ctx.error("UIGEN_CSS", "Invalid custom property name", d.source, page.id);
						continue;
					}
					if (found != variables.end()) {
						choices = found->second;
					}
					if (comma != maxOf<size_t>()) {
						choices.emplace_back(copy(trim(body.sub(comma + 1))));
					}
					if (choices.empty()) {
						ctx.error("UIGEN_CSS", "Variable requires a source definition or fallback",
								d.source, page.id);
						continue;
					}
					for (auto &v : choices) {
						if (expanded.size() < 64 && candidate.size() + v.size() <= 65'536) {
							expanded.emplace_back(toString(StringView(candidate).sub(0, at), v,
									StringView(candidate).sub(end)));
						} else {
							ctx.error("UIGEN_CSS", "Variable expansion limit exceeded", d.source,
									page.id);
							break;
						}
					}
				}
				candidates = move(expanded);
				if (!pending) {
					break;
				}
			}
			for (auto &v : candidates) {
				if (StringView(v).find("var(") != maxOf<size_t>()) {
					ctx.error("UIGEN_CSS", "Cyclic or deeply nested variable", d.source, page.id);
				} else {
					checkCssValue(ctx, page, d, v);
				}
			}
			auto checkTarget = [&](size_t n) {
				auto &e = page.elements[n];
				bool inlineOnly = inlineRange(page, n);
				for (auto &candidate : candidates) {
					auto value = StringView(candidate);
					if (d.name == "display" && word(value, "grid inline-grid")) {
						grid[n] = true;
					}
					if (d.name == "position" && value == "absolute") {
						absolute[n] = true;
					}
					if (StringView(d.name).starts_with("margin") && !zeroMetrics(value)) {
						absoluteMargins.emplace_back(n, &d);
					}
					if ((word(d.name, "width height min-width min-height max-width max-height")
								|| StringView(d.name).starts_with("margin"))
							&& value.find('%') != maxOf<size_t>()) {
						gridPercent.emplace_back(n, &d);
					}
					if (word(e.kind, "text image")) {
						bool unsupported =
								StringView(d.name).starts_with("padding") && !zeroMetrics(value);
						if (d.name == "background-color") {
							document::Color4B color;
							unsupported = readColor(value, color) && color.a != 0;
						}
						if (e.kind == "text" && d.name == "display" && value != "none") {
							unsupported = true;
						}
						if (e.kind == "text" && StringView(d.name).starts_with("overflow")
								&& value != "visible") {
							unsupported = true;
						}
						if (unsupported) {
							ctx
									.error("UIGEN_CSS",
											"This text/image context needs an explicit panel or "
											"scroll " "wrapper",
											d.source, page.id, attr(e, "id"));
						}
					}
				}
				if (d.name == "-xl-z-order") {
					for (auto &candidate : candidates) {
						StringView number(candidate);
						auto value = number.readInteger();
						if (!value || !number.empty() || value.get() < -32'767
								|| value.get() > 32'767) {
							ctx.error("UIGEN_CSS",
									"Drawing order must be an integer in -32767..32767", d.source,
									page.id);
						} else {
							auto key = Pair<size_t, int64_t>{e.parent, value.get()};
							auto inserted = paintOrders.emplace(key, n);
							if (!inserted.second && inserted.first->second != n) {
								ctx.error("UIGEN_CSS",
										"Conflicting explicit sibling drawing orders", d.source,
										page.id, attr(e, "id"));
							}
						}
					}
				}
				if (inlineOnly && !textProperty(d.name)) {
					ctx.error("UIGEN_CSS", "Inline ranges and options accept only text properties",
							d.source, page.id, attr(e, "id"));
				}
				if ((StringView(d.name).starts_with("outline")
							|| StringView(d.name).starts_with("border-"))
						&& !word(e.kind,
								"panel button text-input text-view number-field checkbox select")) {
					ctx.error("UIGEN_CSS", "This widget does not apply outline/radius chrome",
							d.source, page.id, attr(e, "id"));
				}
			};
			if (d.element != NoElement) {
				checkTarget(d.element);
			} else {
				document::StyleContainer::splitSelectorList(d.selector, [&](StringView sel) {
					document::StyleContainer::ComplexSelector c;
					if (document::StyleContainer::parseSelector(trim(sel), c)) {
						for (size_t n = 0; n < page.elements.size(); ++n) {
							if (!page.elements[n].tag.empty()
									&& document::StyleContainer(nullptr).matchComplex(c, n,
											SourceAccess{page})) {
								checkTarget(n);
							}
						}
					}
				});
			}
		}
		for (auto &entry : gridPercent) {
			auto parent = page.elements[entry.first].parent;
			if (parent != NoElement && grid[parent] && !absolute[entry.first]) {
				ctx.error("UIGEN_CSS",
						"Percentage grid-item boxes and margins are outside profile 1",
						entry.second->source, page.id, attr(page.elements[entry.first], "id"));
			}
		}
		for (auto &entry : absoluteMargins) {
			if (absolute[entry.first]) {
				ctx.error("UIGEN_CSS", "Absolute margins require explicit offsets in profile 1",
						entry.second->source, page.id, attr(page.elements[entry.first], "id"));
			}
		}
	}, pool);
	memory::pool::destroy(pool);
}

} // namespace stappler::xenolith::ui::codegen::detail
