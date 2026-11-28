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

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::codegen {
#include "XLUiCodegenPreviewRuntime.h"

static String previewEscape(StringView value) {
	String out;
	for (auto c : value) {
		if (c == '&') {
			out += "&amp;";
		} else if (c == '<') {
			out += "&lt;";
		} else if (c == '>') {
			out += "&gt;";
		} else if (c == '"') {
			out += "&quot;";
		} else {
			out += c;
		}
	}
	return out;
}
static String previewCssString(StringView value) {
	String out;
	for (auto c : value) {
		if (c == '\\' || c == '"') {
			out += '\\';
			out += c;
		} else if (uint8_t(c) < 32 || c == '<') {
			out += toString('\\', "0123456789abcdef"[(uint8_t(c) >> 4) & 15],
					"0123456789abcdef"[uint8_t(c) & 15], ' ');
		} else {
			out += c;
		}
	}
	return out;
}
static String previewStyle(StringView value) {
	String out;
	for (auto c : value) {
		if (c == '<') {
			out += "\\3c ";
		} else {
			out += c;
		}
	}
	return out;
}
static constexpr StringView s_previewNormalization = R"CSS(
html,body { margin:0; padding:0; width:100%; height:100%; overflow:hidden; }
*,*::before,*::after { box-sizing:border-box; }
button,input,textarea,select { appearance:none; border:0; background:transparent; color:inherit; font:inherit; padding:0; margin:0; }
a { color:inherit; text-decoration:none; }
[data-xl-root],[data-xl-root] * { isolation:isolate; }
)CSS";

struct PreviewEmitter {
	SnapshotProvider &provider;
	GenerationResult &result;
	String prefix;
	size_t reviewBytes = 0;
	Map<String, String> references;
	detail::Context *reviewContext = nullptr;
	size_t reviewFile = 0;
	bool fail(StringView path, StringView message) {
		result.diagnostics.emplace_back(
				Diagnostic{"UIGEN_PREVIEW", copy(message), SourceSpan{copy(path)}});
		return false;
	}
	String asset(StringView from, StringView ref, bool review) {
		String path, bytes, identity;
		if (!pathJoin(from, ref, path)) {
			fail(from, "Preview reference must stay within the project");
			return String();
		}
		auto key = toString(review ? "review/" : "resources/", path);
		if (auto found = references.find(key); found != references.end()) {
			return found->second;
		}
		auto status = provider.read(path, bytes, identity);
		auto local = toString(review ? "review/" : "resources/", identity);
		if (status != ReadStatus::Ok
				|| (!result.artifacts.count(toString(prefix, local))
						&& (reviewBytes += bytes.size()) > 64 * 1'024 * 1'024)) {
			result.ioFailure |= status == ReadStatus::Missing;
			fail(from, "Cannot read preview resource");
			return String();
		}
		result.artifacts.emplace(toString(prefix, local), sp::move(bytes));
		auto url = toString("../", local);
		references.emplace(sp::move(key), url);
		return url;
	}
	String css(StringView source, StringView from) {
		String out;
		auto lower = copy(source);
		string::apply_tolower_c(lower);
		if (StringView(lower).find("@import") != maxOf<size_t>()) {
			fail(from, "Review stylesheets must be self-contained");
			return out;
		}
		size_t start = 0;
		while (true) {
			auto begin = StringView(lower).find("url(", start);
			if (begin == maxOf<size_t>()) {
				out.append(source.data() + start, source.size() - start);
				break;
			}
			out.append(source.data() + start, begin - start);
			auto end = source.find(')', begin + 4);
			if (end == maxOf<size_t>()) {
				fail(from, "Unterminated review CSS resource");
				break;
			}
			auto ref = trim(source.sub(begin + 4, end - begin - 4));
			if (ref.size() >= 2
					&& ((ref.front() == '\'' && ref.back() == '\'')
							|| (ref.front() == '"' && ref.back() == '"'))) {
				ref = ref.sub(1, ref.size() - 2);
			}
			out += toString("url(\"", previewCssString(asset(from, ref, true)), "\")");
			start = end + 1;
		}
		return out;
	}
	String element(const Page &page, const Vector<Element> &elements, size_t index, bool review) {
		auto &e = elements[index];
		if (e.tag.empty()) {
			String text = e.text;
			if (review && reviewContext) {
				detail::decode(*reviewContext, reviewFile, e.source.offset, e.text, text);
			}
			return previewEscape(text);
		}
		if (word(e.tag, "script style link meta title")) {
			return String();
		}
		String out = toString('<', e.tag);
		for (auto &a : e.attributes) {
			if (StringView(a.first).starts_with("on")) {
				continue;
			}
			auto value = a.second;
			if (review && reviewContext) {
				detail::decode(*reviewContext, reviewFile, e.source.offset, a.second, value);
			}
			if (a.first == "src") {
				value = asset(page.source, value, review);
			}
			if (review && a.first == "href") {
				continue;
			}
			out += toString(' ', a.first, "=\"", previewEscape(value), "\"");
		}
		out += '>';
		if (!detail::voidTag(e.tag)) {
			for (auto child : e.children) { out += element(page, elements, child, review); }
			out += toString("</", e.tag, '>');
		}
		return out;
	}
	String review(const Page &page, String &styles, Value &scripts) {
		detail::Context ctx{provider};
		size_t file;
		if (!ctx.load(page.source, file)) {
			fail(page.source, "Cannot read review document");
			return String();
		}
		Vector<detail::LexTag> lex;
		if (!detail::scanHtml(ctx, file, lex)) {
			fail(page.source, "Cannot scan review document");
			return String();
		}
		detail::HtmlReader reader{ctx, file, lex};
		html::Parser<detail::HtmlReader> parser(reader);
		parser.parse(StringViewUtf8(ctx.sources[file].text), html::ParserFlags::Relaxed);
		String notes;
		reviewContext = &ctx;
		reviewFile = file;
		auto rawText = [&](const Element &e) {
			String text;
			for (auto c : e.children) { text += reader.elements[c].text; }
			return text;
		};
		for (size_t i = 0; i < reader.elements.size(); ++i) {
			auto &e = reader.elements[i];
			bool inside = false;
			for (auto p = e.parent; p != NoElement; p = reader.elements[p].parent) {
				if (has(reader.elements[p], "data-xl-annotation")) {
					inside = true;
					break;
				}
			}
			if (inside) {
				continue;
			}
			if (has(e, "data-xl-annotation")) {
				notes += element(page, reader.elements, i, true);
				continue;
			}
			if (!has(e, "data-xl-review")) {
				continue;
			}
			if (e.tag == "link") {
				String path, bytes, identity;
				if (!pathJoin(page.source, attr(e, "href"), path)) {
					fail(page.source, "Review stylesheet must stay within the project");
				} else {
					auto status = provider.read(path, bytes, identity);
					if (status != ReadStatus::Ok) {
						result.ioFailure |= status == ReadStatus::Missing;
						fail(page.source, "Cannot read review stylesheet");
					} else {
						styles += css(bytes, identity);
					}
				}
			} else if (e.tag == "style") {
				styles += css(rawText(e), page.source);
			} else if (e.tag == "script") {
				if (has(e, "type")
						&& !word(attr(e, "type"), "text/javascript application/javascript")) {
					fail(page.source, "Review handlers must be standalone classic scripts");
					continue;
				}
				String name;
				if (has(e, "src")) {
					name = asset(page.source, attr(e, "src"), true);
					if (name.size() >= 3) {
						name.erase(0, 3);
					}
				} else {
					name = toString("review/", page.id, '-', i, ".js");
					result.artifacts.emplace(toString(prefix, name), rawText(e));
				}
				if (!name.empty()) {
					scripts.addString(toString(prefix, name));
				}
			}
		}
		reviewContext = nullptr;
		return notes;
	}
};
GenerationResult preview(SourceProvider &provider, StringView manifest) {
	SnapshotProvider snapshot(provider);
	auto validation = validate(snapshot, manifest);
	GenerationResult result;
	result.diagnostics = sp::move(validation.diagnostics);
	result.ioFailure = validation.ioFailure;
	if (!result.valid()) {
		return result;
	}
	result.project = sp::move(validation.project);
	auto unit = toString(result.project.unit, "-preview");
	PreviewEmitter emitter{snapshot, result, toString(unit, ".assets/")};
	Value project, pages(Value::Type::ARRAY), actions(Value::Type::ARRAY),
			scripts(Value::Type::ARRAY);
	project.setString(result.project.entry, "entry");
	project.setString(result.project.home, "home");
	for (auto &action : result.project.actions) { actions.addString(action); }
	scripts.addString("demo-actions.js");
	String fontCss;
	for (const auto &face : result.project.fonts.asArray()) {
		auto url = emitter.asset(manifest, face.getString("source"), false);
		fontCss += toString("@font-face{font-family:\"", previewCssString(face.getString("family")),
				"\"", ";src:url(\"", previewCssString(url), "\");font-weight:",
				face.hasValue("weight") ? toString(face.getInteger("weight")) : String("400"),
				";font-style:", face.getString("style") == "italic" ? "italic" : "normal", ";}");
	}
	for (auto &page : result.project.pages) {
		Value descriptor;
		descriptor.setString(page.id, "id");
		descriptor.setString(page.kind, "kind");
		descriptor.setString(page.mount, "mount");
		descriptor.setString(page.capture, "capture");
		descriptor.setString(page.title, "title");
		auto file = toString(emitter.prefix, "pages/", page.id, ".html");
		descriptor.setString(file, "file");
		Value events(Value::Type::ARRAY);
		auto event = [&](size_t index, StringView kind, StringView operation, StringView target) {
			Value item;
			item.setString(copy(attr(page.elements[index], "id")), "id");
			item.setString(copy(kind), "kind");
			item.setString(page.elements[index].kind, "widget");
			item.setString(copy(operation), "operation");
			item.setString(copy(target), "target");
			events.addValue(sp::move(item));
		};
		for (auto &nav : page.navigation) {
			event(nav.element, "activate", nav.operation, nav.target);
		}
		for (size_t i = 0; i < page.elements.size(); ++i) {
			auto &e = page.elements[i];
			if (e.tag == "label" && has(e, "for")) {
				event(i, "activate", "focus", attr(e, "for"));
			}
			for (auto key : {StringView("data-xl-action"), StringView("data-xl-on-change"),
					 StringView("data-xl-on-submit")}) {
				if (has(e, key)) {
					event(i,
							key == "data-xl-action"				 ? "activate"
									: key == "data-xl-on-change" ? "change"
																 : "submit",
							"action", attr(e, key));
				}
			}
		}
		descriptor.setValue(sp::move(events), "events");
		String styles, notes = emitter.review(page, styles, scripts);
		String css;
		for (auto &sheet : page.styles) {
			css += sheet.text;
			css += '\n';
		}
		auto head =
				toString("<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>",
						previewEscape(page.title), "</title><style>", s_previewNormalization,
						previewStyle(toString(fontCss, css, styles)), "</style></head><body>");
		String html = emitter.element(page, page.elements, 0, false);
		auto marker = html.find("<head></head>");
		if (marker != maxOf<size_t>()) {
			auto start = head.find("<head>") + 6;
			auto content = head.substr(start, head.find("</head>") - start);
			html.replace(marker, 13, toString("<head>", content, "</head>"));
		}
		result.artifacts.emplace(file, toString("<!doctype html>", html));
		if (!notes.empty()) {
			auto name = toString(emitter.prefix, "pages/", page.id, ".notes.html");
			descriptor.setString(name, "notes");
			result.artifacts.emplace(name,
					toString(head,
							R"(<style>html,body{background:transparent!important}[data-xl-annotation]{display:flex}</style>)",
							notes, "</body></html>"));
		}
		pages.addValue(sp::move(descriptor));
	}
	project.setValue(sp::move(pages), "pages");
	project.setValue(sp::move(actions), "actions");
	Value uniqueScripts(Value::Type::ARRAY);
	Map<String, bool> scriptNames;
	for (auto &script : scripts.getArray()) {
		if (scriptNames.emplace(script.getString(), true).second) {
			uniqueScripts.addString(script.getString());
		}
	}
	project.setValue(sp::move(uniqueScripts), "scripts");
	result.artifacts.emplace("project.json", data::toString(project));
	result.artifacts.emplace("runtime.js", copy(s_previewRuntime));
	result.artifacts.emplace("demo-actions.js",
			"for(const name of "
			"xluigen.declaredActions){xluigen.registerAction(name,event=>{xluigen.demoActions=xluigen.demoActions||{};"
			"xluigen.demoActions[name]=(xluigen.demoActions[name]||0)+1;window.dispatchEvent(new "
			"CustomEvent('xluigen-demo-action',{detail:{action:name,source:event.source}}));return "
			"true;});}\n");
	result.artifacts.emplace("index.html",
			"<!doctype html><html><head><meta charset=\"utf-8\"><title>Xenolith "
			"preview</"
			"title><style>html,body,#preview{margin:0;width:100%;height:100%;overflow:hidden}#"
			"preview{position:relative}iframe{position:absolute;border:0;inset:0}iframe[hidden]{"
			"display:none}</style></head><body><main id=\"preview\"></main><script "
			"src=\"runtime.js\"></script></body></html>\n");
	if (!result.valid()) {
		result.artifacts.clear();
		return result;
	}
	Value outputs;
	outputs.setInteger(1, "version");
	outputs.setString(unit, "unit");
	auto &files = outputs.emplace("files");
	files = Value(Value::Type::ARRAY);
	uint64_t hash = 14'695'981'039'346'656'037ULL;
	for (auto &item : result.artifacts) {
		files.addString(item.first);
		for (uint8_t c : item.first) { hash = (hash ^ c) * 1'099'511'628'211ULL; }
		for (uint8_t c : item.second) { hash = (hash ^ c) * 1'099'511'628'211ULL; }
	}
	files.addString(toString(unit, ".outputs.json"));
	outputs.setString(toString(hash), "hash");
	result.artifacts.emplace(toString(unit, ".outputs.json"), data::toString(outputs));
	return result;
}
} // namespace stappler::xenolith::ui::codegen
