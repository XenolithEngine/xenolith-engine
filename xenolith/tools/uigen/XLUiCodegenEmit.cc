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

static String cppString(StringView value) {
	String out("\"");
	for (auto c : value) {
		if (c == '\\' || c == '"') {
			out += '\\';
			out += c;
		} else if (uint8_t(c) < 32 || uint8_t(c) == 127) {
			out += '\\';
			out += char('0' + ((uint8_t(c) >> 6) & 7));
			out += char('0' + ((uint8_t(c) >> 3) & 7));
			out += char('0' + (uint8_t(c) & 7));
		} else {
			out += c;
		}
	}
	out += '"';
	return out;
}

static bool textRun(const Page &page, size_t index) {
	auto &element = page.elements[index];
	for (auto child : element.children) {
		auto &e = page.elements[child];
		if (!e.tag.empty() && e.tag != "br" && e.kind != "text") {
			return false;
		}
		if (!textRun(page, child)) {
			return false;
		}
	}
	return true;
}

static String plainText(const Page &page, size_t index) {
	auto &element = page.elements[index];
	String text = element.tag == "br" ? String("\n") : element.text;
	for (auto child : element.children) { text += plainText(page, child); }
	return text;
}

static String enumValue(const Element &e, StringView name,
		sprt::initializer_list<Pair<StringView, StringView>> entries, StringView fallback) {
	auto value = attr(e, name);
	for (auto &entry : entries) {
		if (entry.first == value) {
			return copy(entry.second);
		}
	}
	return copy(fallback);
}

static String emitPage(const Project &project, const Page &page, size_t pageIndex,
		SourceProvider &provider) {
	StringStream out;
	out << "static Rc<View> page" << pageIndex << "(const BuildContext &context) {\n"
		<< " auto view = Rc<View>::create(" << cppString(page.id) << ", " << page.elements.size()
		<< ");\n if (!view) { return nullptr; }\n";
	Vector<size_t> owners(page.elements.size(), NoElement);
	for (size_t i = 0; i < page.elements.size(); ++i) {
		auto &e = page.elements[i];
		if (e.tag.empty()) {
			if (e.parent != NoElement) {
				out << " view->appendText("
					<< (owners[e.parent] == NoElement ? String("NoElement")
													  : toString(owners[e.parent]))
					<< ", " << e.parent << ", " << cppString(e.text) << ");\n";
			}
			continue;
		}
		auto inheritedOwner = e.parent == NoElement ? NoElement : owners[e.parent];
		bool phantom = inheritedOwner != NoElement || word(e.tag, "head option br")
				|| (e.parent != NoElement && page.elements[e.parent].kind == "select");
		auto kind = StringView(e.kind);
		String expression;
		if (phantom) {
			expression = "Rc<Node>::create()";
		} else if (kind == "text") {
			expression = "Rc<SourceLabel>::create()";
		} else if (kind == "text-input") {
			expression = "Rc<TextInput>::create()";
		} else if (kind == "text-view") {
			expression = "Rc<TextView>::create()";
		} else if (kind == "number-field") {
			expression = "Rc<NumberField>::create()";
		} else if (kind == "checkbox") {
			expression = "Rc<Checkbox>::create()";
		} else if (kind == "select") {
			expression = "Rc<SourceSelect>::create()";
		} else if (kind == "button") {
			expression = "Rc<Button>::create()";
		} else if (word(kind, "panel scroll")) {
			expression = "Rc<Panel>::create()";
		} else if (kind == "image") {
			String path, bytes, identity;
			pathJoin(page.source, attr(e, "src"), path);
			provider.read(path, bytes, identity);
			expression = toString("makeImage(context, ",
					cppString(toString(project.unit, ".assets/", identity)),
					filepath::lastExtension(attr(e, "src")) == "svg" ? ", true)" : ", false)");
		} else {
			expression = toString("context.create(", cppString(kind), ", ",
					cppString(attr(e, "id")), ')');
		}
		out << " auto n" << i << " = " << expression << ";\n";
		auto parent = e.parent == NoElement ? String("NoElement") : toString(e.parent);
		auto physicalParent = phantom || e.parent == NoElement ? String("NoElement") : parent;
		auto control = inheritedOwner != NoElement ? toString(inheritedOwner) : toString(i);
		out << " if (!view->add(" << i << ", n" << i << ", " << parent << ", " << physicalParent
			<< ", " << cppString(e.tag) << ", " << cppString(attr(e, "id")) << ", "
			<< cppString(attr(e, "class")) << ", " << cppString(attr(e, "data-xl-bind")) << ", "
			<< cppString(attr(e, "style")) << ", " << control << ")) { return nullptr; }\n";
		if (!phantom && word(kind, "panel scroll")) {
			out << " n" << i << "->setPathColor(Color4B(0, 0, 0, 0), true);\n";
		}
		if (inheritedOwner != NoElement) {
			owners[i] = inheritedOwner;
		} else if (!phantom && (kind == "text" || (kind == "button" && textRun(page, i)))) {
			owners[i] = i;
		}
		if (e.tag == "br" && inheritedOwner != NoElement) {
			out << " view->appendText(" << inheritedOwner << ", " << i << ", \"\\n\");\n";
		}
		if (e.tag == "option") {
			out << " view->addOption(" << i << ", " << e.parent << ", "
				<< cppString(attr(e, "value")) << ", " << (has(e, "disabled") ? "false" : "true")
				<< ");\n";
		}
		if (phantom) {
			continue;
		}
		if (word(kind, "text-input text-view number-field")) {
			auto layout = enumValue(e, "data-xl-layout",
					{{"text", "Text"}, {"integer", "Integer"}, {"decimal", "Decimal"},
						{"hex", "Hex"}, {"phone", "Phone"}, {"ipv4", "IPv4"}, {"ipv6", "IPv6"},
						{"host-url", "HostUrl"}},
					"Auto");
			auto returnKey = enumValue(e, "data-xl-return",
					{{"done", "Done"}, {"next", "Next"}, {"enter", "Enter"}}, "Inherit");
			uint32_t flags = 0;
			if (word("signed", attr(e, "data-xl-input-flags"))) {
				flags |= 1;
			}
			if (word("hex-prefix", attr(e, "data-xl-input-flags"))) {
				flags |= 2;
			}
			if (word("ipv6-brackets", attr(e, "data-xl-input-flags"))) {
				flags |= 4;
			}
			if (word("ipv6-zone", attr(e, "data-xl-input-flags"))) {
				flags |= 8;
			}
			auto type = attr(e, "type");
			String inputType = type == "url" ? "TextInputType::Text_Url"
					: type == "tel"			 ? "TextInputType::Phone"
											 : "TextInputType::Text";
			if (kind == "text-view") {
				inputType += " | TextInputType::MultiLineBit";
			}
			auto value = kind == "text-view" && !has(e, "value") ? plainText(page, i)
																 : copy(attr(e, "value"));
			if (type == "password") {
				value.clear();
			}
			out << " configureTextInput(n" << i << ", " << cppString(value) << ", "
				<< cppString(attr(e, "placeholder")) << ", " << inputType
				<< ", TextInputPasswordMode::" << (type == "password" ? "ShowNone" : "NotPassword")
				<< ", TextInputHints{TextInputLayout::" << layout << ", TextInputHintFlags("
				<< flags << "), TextInputReturn::" << returnKey << "}, "
				<< (!has(e, "disabled") ? "true" : "false") << ", "
				<< (has(e, "readonly") ? "true" : "false") << ", "
				<< (has(e, "maxlength") ? "true" : "false") << ", "
				<< (has(e, "maxlength") ? copy(attr(e, "maxlength")) : String("0")) << ");\n";
			if (kind == "number-field") {
				out << " n" << i << "->setLiveCommit(false);\n n" << i << "->setInteger("
					<< (layout == "Integer" ? "true" : "false") << ");\n";
				if (has(e, "min") || has(e, "max")) {
					out << " n" << i << "->setRange("
						<< (has(e, "min") ? copy(attr(e, "min"))
										  : "-sprt::numeric_limits<double>::max()")
						<< ", "
						<< (has(e, "max") ? copy(attr(e, "max"))
										  : "sprt::numeric_limits<double>::max()")
						<< ");\n";
				}
				if (has(e, "step")) {
					out << " n" << i << "->setStep(" << attr(e, "step") << ");\n";
				}
			}
		} else if (kind == "checkbox") {
			out << " n" << i << "->setChecked(" << (has(e, "checked") ? "true" : "false")
				<< ", true);\n";
		} else if (kind == "select") {
			out << " { Vector<SelectOption> options;\n";
			String selected;
			bool selectedSet = false;
			for (auto child : e.children) {
				auto &option = page.elements[child];
				if (option.tag != "option") {
					continue;
				}
				auto title = plainText(page, child);
				auto value = has(option, "value") ? copy(attr(option, "value")) : title;
				out << " options.emplace_back(SelectOption{" << cppString(value) << ", "
					<< cppString(title) << ", IconName::None, "
					<< (has(option, "disabled") ? "false" : "true") << "});\n";
				if ((!selectedSet && !has(option, "disabled")) || has(option, "selected")) {
					selected = value;
					selectedSet = true;
				}
			}
			if (has(e, "value")) {
				selected = copy(attr(e, "value"));
			}
			out << " n" << i << "->setOptions(options); n" << i << "->setValue("
				<< cppString(selected) << ", true); }\n";
		}
		if (has(e, "required")) {
			out << " applyControlRequired(n" << i << ", true);\n";
		}
		if (has(e, "disabled") && word(kind, "button checkbox select")) {
			out << " n" << i << "->setEnabled(false);\n";
		}
		if (kind == "scroll") {
			out << " n" << i
				<< "->addSystem(Rc<ScrollSystem>::create(document::Overflow::Auto, "
				   "document::Overflow::Auto));\n";
		}
	}
	String css;
	for (auto &style : page.styles) {
		if (style.element == NoElement) {
			css += style.text;
			css += '\n';
		}
	}
	out << " Vector<EventDescriptor> events;\n";
	for (auto &nav : page.navigation) {
		out << " events.emplace_back(EventDescriptor{" << nav.element << ", \"activate\", "
			<< cppString(nav.operation) << ", " << cppString(nav.target) << "});\n";
	}
	for (size_t i = 0; i < page.elements.size(); ++i) {
		auto &e = page.elements[i];
		if (e.tag == "label" && has(e, "for")) {
			out << " events.emplace_back(EventDescriptor{" << i << ", \"activate\", \"focus\", "
				<< cppString(attr(e, "for")) << "});\n";
		}
		for (auto key : {StringView("data-xl-action"), StringView("data-xl-on-change"),
				 StringView("data-xl-on-submit")}) {
			if (has(e, key)) {
				out << " events.emplace_back(EventDescriptor{" << i << ", "
					<< cppString(key == "data-xl-action"			? "activate"
									   : key == "data-xl-on-change" ? "change"
																	: "submit")
					<< ", \"action\", " << cppString(attr(e, key)) << "});\n";
			}
		}
	}
	out << " if (!view->finish(" << page.root << ", " << cppString(css)
		<< ", events, context.fontController)) { return nullptr; }\n return view;\n}\n";
	return out.str();
}

class SnapshotProvider : public SourceProvider {
public:
	explicit SnapshotProvider(SourceProvider &source) : _source(source) { }
	ReadStatus read(StringView path, String &bytes, String &identity) override {
		auto it = _files.find(path);
		if (it == _files.end()) {
			Entry entry;
			entry.status = _source.read(path, entry.bytes, entry.identity);
			if (entry.status == ReadStatus::Ok && entry.identity != path) {
				_files.emplace(entry.identity, entry);
			}
			it = _files.emplace(copy(path), move(entry)).first;
		}
		bytes = it->second.bytes;
		identity = it->second.identity;
		return it->second.status;
	}

private:
	struct Entry {
		String bytes;
		String identity;
		ReadStatus status = ReadStatus::Missing;
	};
	SourceProvider &_source;
	Map<String, Entry> _files;
};

GenerationResult generate(SourceProvider &provider, StringView manifest) {
	SnapshotProvider snapshot(provider);
	auto validation = validate(snapshot, manifest);
	GenerationResult result;
	result.diagnostics = move(validation.diagnostics);
	result.ioFailure = validation.ioFailure;
	if (!result.valid()) {
		return result;
	}
	result.project = move(validation.project);
	auto &project = result.project;
	auto prefix = toString(project.unit, ".assets/");
	Value resources, sources;
	Value dependencies(Value::Type::ARRAY);
	for (auto &path : project.dependencies) { dependencies.addString(path); }
	sources.setValue(move(dependencies), "dependencies");
	sources.setInteger(1, "version");
	for (auto &asset : project.assets) {
		String bytes, identity;
		if (snapshot.read(asset.path, bytes, identity) != ReadStatus::Ok
				|| identity != asset.path) {
			result.ioFailure = true;
			result.diagnostics.emplace_back(Diagnostic{"UIGEN_RESOURCE",
				"Cannot read validated asset", SourceSpan{asset.path}});
			result.artifacts.clear();
			return result;
		}
		result.artifacts.emplace(toString(prefix, asset.path), move(bytes));
		resources.setString(toString(prefix, asset.path), asset.path);
	}
	uint64_t guardHash = 14'695'981'039'346'656'037ULL;
	for (uint8_t c : toString(manifest, '/', project.nameSpace, '/', project.unit)) {
		guardHash = (guardHash ^ c) * 1'099'511'628'211ULL;
	}
	auto guard = toString("XLUIGEN_", guardHash, "_GEN_H_");
	StringStream header, code;
	header << "#ifndef " << guard << "\n#define " << guard << "\n#include \"XLUiGenerated.h\"\n"
		   << "namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::generated::"
		   << project.nameSpace << " {\nSP_PUBLIC const Project &" << project.unit
		   << "();\n}\n#endif\n";
	code << "#include " << cppString(toString(project.unit, ".gen.h"))
		 << "\n#include \"XLUiScrollSystem.h\"\n#include \"XLInteractiveComponent.h\"\n"
		 << "namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::generated::"
		 << project.nameSpace << " {\n";
	for (size_t i = 0; i < project.pages.size(); ++i) {
		code << emitPage(project, project.pages[i], i, snapshot);
	}
	code << "const Project &" << project.unit
		 << "() {\n static const Vector<PageDescriptor> pages{\n";
	for (size_t i = 0; i < project.pages.size(); ++i) {
		auto &page = project.pages[i];
		code << " {" << cppString(page.id) << ", " << cppString(page.kind) << ", "
			 << cppString(page.mount) << ", " << cppString(page.capture) << ", &page" << i << ", "
			 << cppString(page.title) << "},\n";
		Value entry;
		entry.setString(page.source, "file");
		auto &elements = entry.emplace("elements");
		elements = Value(Value::Type::ARRAY);
		for (auto &e : page.elements) {
			if (e.tag.empty()) {
				continue;
			}
			Value element;
			element.setString(copy(attr(e, "id")), "id");
			element.setString(e.tag, "tag");
			element.setInteger(e.source.offset, "offset");
			element.setInteger(e.source.length, "length");
			element.setString(e.kind, "kind");
			for (auto &attribute : e.attributes) {
				auto name = StringView(attribute.first);
				if (name.starts_with("aria-")
						|| (name.starts_with("data-") && !name.starts_with("data-xl-"))) {
					element.emplace("metadata").setString(attribute.second, attribute.first);
				}
			}
			elements.addValue(move(element));
		}
		sources.emplace("pages").setValue(move(entry), page.id);
	}
	code << " };\n static const Vector<StringView> resources{";
	for (auto &asset : project.assets) { code << cppString(toString(prefix, asset.path)) << ','; }
	code << "};\n static const Vector<FontDescriptor> fonts{";
	for (const auto &face : project.fonts.asArray()) {
		String path, bytes, identity;
		pathJoin(manifest, face.getString("source"), path);
		snapshot.read(path, bytes, identity);
		code << "{" << cppString(face.getString("family")) << ", "
			 << cppString(toString(prefix, identity)) << ", "
			 << (face.hasValue("weight") ? face.getInteger("weight") : 400) << ", "
			 << (face.getString("style") == "italic" ? "true" : "false") << "},";
	}
	code << "};\n static const Project value{" << cppString(project.unit) << ", "
		 << cppString(project.entry) << ", " << cppString(project.home)
		 << ", pages, resources, fonts};\n return value;\n}\n}\n";
	result.artifacts.emplace(toString(project.unit, ".gen.h"), header.str());
	result.artifacts.emplace(toString(project.unit, ".gen.cpp"), code.str());
	result.artifacts.emplace(toString(project.unit, ".resources.json"), data::toString(resources));
	result.artifacts.emplace(toString(project.unit, ".sources.json"), data::toString(sources));
	// Hash semantic output and assets, excluding diagnostic source positions and review input.
	uint64_t hash = 14'695'981'039'346'656'037ULL;
	auto fold = [&](const String &bytes) {
		for (uint8_t c : bytes) { hash = (hash ^ c) * 1'099'511'628'211ULL; }
	};
	fold("xluigen/1/backend-1");
	Value outputs;
	outputs.setInteger(1, "version");
	outputs.setString(project.unit, "unit");
	auto &files = outputs.emplace("files");
	files = Value(Value::Type::ARRAY);
	for (auto &artifact : result.artifacts) {
		files.addString(artifact.first);
		if (artifact.first != toString(project.unit, ".sources.json")) {
			fold(artifact.first);
			fold(artifact.second);
		}
	}
	files.addString(toString(project.unit, ".outputs.json"));
	outputs.setString(toString(hash), "hash");
	result.artifacts.emplace(toString(project.unit, ".outputs.json"), data::toString(outputs));
	return result;
}

} // namespace stappler::xenolith::ui::codegen
