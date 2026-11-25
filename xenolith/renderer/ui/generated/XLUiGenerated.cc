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

#include "XLUiGenerated.h"
#include "XLUiLayoutSystem.h"
#include "XLUiScrollSystem.h"
#include "XL2dVectorSprite.h"
#include "XLResourceCache.h"
#include "XLDirector.h"
#include "XLAppThread.h"
#include "SPBitmapFormat.h"
#include "SPFilesystem.h"
#include "XLUiFormSystem.h"
#include "XLUiFormAdapters.h"
#include <sprt/cxx/atomic>

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::generated {

void SourceSelect::addSourceOption(Node *node, StringView value, bool enabled) {
	_sourceOptions.emplace_back(Option{node, value.str<Interface>(), enabled});
	node->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> source) {
		source->state = [this, value = value.str<Interface>(), enabled] {
			return (enabled ? uint32_t(InteractiveState::Enabled) : 0U)
					| (getValue() == value ? uint32_t(InteractiveState::Checked) : 0U);
		};
		return true;
	});
}
void SourceSelect::refreshSource() {
	auto label = getLabel();
	for (auto &option : _sourceOptions) {
		if (getValue() == option.value) {
			setOrUpdateComponent<SourceText>([&](NotNull<SourceText> text) {
				text->label = label;
				text->ranges.clear();
				text->stamp.clear();
				text->ranges.emplace_back(
						SourceText::Range{option.node, 0, uint32_t(label->getString().size())});
				return true;
			});
			return;
		}
	}
	removeComponent<SourceText>();
	label->clearStyles();
}
void SourceSelect::updateContent() {
	Select::updateContent();
	if (!_sourceOptions.empty()) {
		refreshSource();
	}
	if (_sourceValue != getValue()) {
		_sourceValue = getValue().str<Interface>();
		for (auto node = this->getComponent<SourceElement>() ? static_cast<Node *>(this) : nullptr;
				node; node = sourceStyleParent(node)) {
			if (auto styles = node->getSystemByType<StyleSystem>()) {
				styles->invalidateStyles();
				break;
			}
		}
	}
}
Rc<MenuSource> SourceSelect::makeSource() {
	auto source = Select::makeSource();
	for (auto &option : _sourceOptions) {
		if (auto item = source->getItem(option.value)) {
			if (auto button = dynamic_cast<MenuSourceButton *>(item)) {
				button->setTitleStyle(
						resolveSourceText(option.node, getLabel()->getFontController()));
			}
		}
	}
	return source;
}

void SourceLabel::setContentSize(const Size2 &value) {
	auto size = value;
	if (auto source = getComponent<SourceElement>()) {
		if (source->fixed.width >= 0) {
			size.width = source->fixed.width;
		}
		if (source->fixed.height >= 0) {
			size.height = source->fixed.height;
		}
	}
	basic2d::Label::setContentSize(constrainSourceSize(this, size));
}

static sprt::atomic<uint64_t> s_generation{1};

FileInfo BuildContext::file(StringView path) const {
	return resource ? resource(path) : FileInfo{path, FileCategory::Embedded};
}
void BuildContext::error(StringView message) const {
	if (diagnostic) {
		diagnostic(message);
	} else {
		log::source().error("UiGenerated", message);
	}
}
Rc<Node> BuildContext::create(StringView factory, StringView element) const {
	if (factories) {
		auto it = factories->find(factory);
		if (it != factories->end()) {
			return it->second();
		}
	}
	error(toString("Missing widget factory ", factory, " at ", element));
	return nullptr;
}
bool BuildContext::prepare(SpanView<StringView> resources, SpanView<FontDescriptor> faces) const {
	for (auto path : resources) {
		if (!filesystem::exists(file(path))) {
			error(toString("Missing resource ", path));
			return false;
		}
	}
	if (!fonts && _fontsPrepared) {
		return true;
	}
	if (!faces.empty() && !fonts) {
		error("Font builder is required");
		return false;
	}
	for (auto &face : faces) {
		auto source = fonts->getFontSource(face.source);
		if (!source) {
			font::FontLayoutParameters parameters;
			parameters.fontWeight = font::FontWeight(face.weight);
			parameters.fontStyle = face.italic ? font::FontStyle::Italic : font::FontStyle::Normal;
			source = fonts->addFontSource(face.source,
					filesystem::readIntoMemory<Interface>(file(face.source)), parameters);
		}
		auto family = face.family.str<Interface>();
		string::apply_tolower_c(family);
		if (!source || !fonts->addFontFaceQuery(family, source)) {
			error(toString("Cannot register font ", face.family));
			return false;
		}
	}
	_fontsPrepared = true;
	return true;
}

View::~View() { dispose(); }
void View::dispose() {
	if (!_live) {
		return;
	}
	setActive(false);
	_live = false;
	_action = nullptr;
	_navigation = nullptr;
	_diagnostic = nullptr;
	for (auto &entry : _eventListeners) { entry.first->removeSystem(entry.second); }
	_eventListeners.clear();
	for (auto &node : _elements) {
		if (auto button = dynamic_cast<Button *>(node.get())) {
			button->setCallback(nullptr);
		}
		if (auto input = dynamic_cast<TextInput *>(node.get())) {
			input->setCallback(nullptr);
			input->setStateObserver(nullptr);
			input->setEnterCallback(nullptr);
		}
		if (auto select = dynamic_cast<Select *>(node.get())) {
			select->setChangeCallback(nullptr);
		}
		if (auto check = dynamic_cast<Checkbox *>(node.get())) {
			check->setCallback(nullptr);
		}
		if (auto number = dynamic_cast<NumberField *>(node.get())) {
			number->setValueCallback(nullptr);
		}
	}
	if (auto document = getDocument()) {
		if (_fontListener) {
			document->removeSystem(_fontListener);
		}
		if (_resolver) {
			document->removeSystem(_resolver);
		}
		if (_styles) {
			document->removeSystem(_styles);
		}
	}
	for (auto &node : _elements) {
		if (auto select = dynamic_cast<SourceSelect *>(node.get())) {
			select->clearSourceOptions();
		}
		if (node) {
			node->removeComponent<SourceText>();
			node->removeComponent<SourceElement>();
		}
	}
	_styles = nullptr;
	_resolver = nullptr;
	_fontListener = nullptr;
	StyleResolver::dropMatchCache();
}
bool View::init(PageId page, size_t count) {
	_page = page.str<Interface>();
	_elements.resize(count);
	_generation = s_generation.fetch_add(1);
	return true;
}
Node *View::getDocument() const { return element(0); }
Node *View::getRoot() const { return element(_root); }
Node *View::element(size_t index) const {
	return index < _elements.size() ? _elements[index].get() : nullptr;
}
Node *View::find(StringView id) const {
	auto it = _ids.find(id);
	return it == _ids.end() ? nullptr : it->second;
}
Node *View::findBinding(StringView id) const {
	auto it = _bindings.find(id);
	return it == _bindings.end() ? nullptr : it->second;
}
Node *View::find(const ElementRef &ref) const {
	return _live && ref.generation == _generation ? find(ref.id) : nullptr;
}
ElementRef View::ref(StringView id) const {
	return _live && find(id) ? ElementRef{_generation, id.str<Interface>()} : ElementRef{};
}

bool View::add(size_t index, Rc<Node> node, size_t parent, size_t physicalParent, StringView tag,
		StringView id, StringView classes, StringView binding, StringView inlineStyle,
		size_t control) {
	if (!node || index >= _elements.size() || node->getParent()
			|| node->getComponent<SourceElement>()) {
		return false;
	}
	_elements[index] = node;
	SourceElement source;
	source.identity.type = tag.str<Interface>();
	source.identity.name = id.str<Interface>();
	classes.split<StringView::WhiteSpace>([&](StringView name) {
		if (!name.empty()) {
			source.identity.classes.emplace(name.str<Interface>());
		}
	});
	source.parent = element(parent);
	source.scope = getDocument();
	source.paintOrder = source.defaultPaintOrder = 0;
	source.control = element(control);
	source.inlineStyle = inlineStyle.str<Interface>();
	node->setComponent<SourceElement>(sp::move(source));
	if (auto p = element(parent)) {
		p->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> value) {
			value->children.emplace_back(node.get());
			return true;
		});
	}
	if (!id.empty()) {
		_ids.emplace(id.str<Interface>(), node.get());
		node->setName(id);
	}
	if (!binding.empty()) {
		_bindings.emplace(binding.str<Interface>(), node.get());
	}
	if (auto p = element(physicalParent)) {
		p->addChild(node, ZOrder(int16_t(index)));
		node->setAnchorPoint(Anchor::TopLeft);
	}
	return true;
}

void View::appendText(size_t ownerIndex, size_t sourceIndex, StringView value) {
	auto owner = element(ownerIndex);
	auto source = element(sourceIndex);
	if (!source || value.empty()) {
		return;
	}
	source->setOrUpdateComponent<SourceElement>([](NotNull<SourceElement> source) {
		source->hasText = source->identity.type != "br";
		return true;
	});
	if (!owner) {
		return;
	}
	auto label = dynamic_cast<basic2d::Label *>(owner);
	if (auto button = dynamic_cast<Button *>(owner)) {
		label = button->getLabel();
	}
	if (!label) {
		return;
	}
	auto begin = uint32_t(label->getString().size());
	label->append(value);
	label->setVisible(true);
	auto length = uint32_t(label->getString().size()) - begin;
	owner->setOrUpdateComponent<SourceText>([&](NotNull<SourceText> text) {
		text->label = label;
		text->ranges.emplace_back(SourceText::Range{source, begin, length});
		return true;
	});
}

void View::addOption(size_t index, size_t parent, StringView value, bool enabled) {
	if (auto select = dynamic_cast<SourceSelect *>(element(parent))) {
		select->addSourceOption(element(index), value, enabled);
	}
}

bool View::finish(size_t root, StringView css, SpanView<EventDescriptor> events,
		font::FontController *controller) {
	_root = root;
	if (!getRoot() || !getDocument()) {
		return false;
	}
	auto system = Rc<StyleSystem>::create(css);
	if (!system) {
		return false;
	}
	auto sheet = system->getStyleSheet();
	for (auto &node : _elements) {
		if (auto source = node ? node->getComponent<SourceElement>() : nullptr;
				source && !source->inlineStyle.empty()) {
			sheet->getInlineStyle(source->inlineStyle);
		}
	}
	sheet->setSourceScope(true);
	_styles = getDocument()->addSystem(sp::move(system));
	_resolver = getDocument()->addSystem(Rc<StyleResolver>::create(true));
	if (controller) {
		_fontListener = getDocument()->addSystem(Rc<EventListener>::create());
		auto refresh = [this](const Event &) {
			if (_styles) {
				_styles->invalidateStyles();
			}
		};
		_fontListener->listenForEventWithObject(font::FontController::onLoaded, controller,
				refresh);
		_fontListener->listenForEventWithObject(font::FontController::onFontSourceUpdated,
				controller, refresh);
	}
	for (auto &node : _elements) {
		if (auto select = dynamic_cast<SourceSelect *>(node.get())) {
			select->refreshSource();
		}
	}
	_events.assign(events.begin(), events.end());
	if (_styles) {
		_styles->invalidateStyles();
	}
	return _styles && _resolver;
}

void View::apply(const Size2 &extent, float density) {
	if (!_live || !_styles || !_resolver) {
		return;
	}
#if XL_FRAME_ACCOUNT
	_applyAccount = ApplyAccount{};
	auto stamp = core::getAccountClock();
	auto charge = [&](uint64_t &bucket) {
		auto now = core::getAccountClock();
		bucket += now - stamp;
		stamp = now;
	};
#endif
	document::MediaParameters media;
	media.surfaceSize = extent;
	media.density = density;
	_styles->setMediaParameters(media);
	getDocument()->setContentSize(extent);
	_styles->invalidateStyles();
#if XL_FRAME_ACCOUNT
	charge(_applyAccount.setup);
#endif
	_resolver->apply();
#if XL_FRAME_ACCOUNT
	charge(_applyAccount.style);
#endif
	if (auto body = element(2)) {
		body->setPosition(Vec2(0, extent.height));
	}
	// Percentage bases settle with source geometry; stable geometry needs no further pass.
	struct Geometry {
		Vec3 position;
		Size2 size;
		bool displayed;
		bool operator==(const Geometry &) const = default;
	};
	auto geometry = [&] {
		Vector<Geometry> result;
		result.reserve(_elements.size());
		for (auto &node : _elements) {
			if (node) {
				result.emplace_back(Geometry{node->getPosition(), node->getContentSize(), node->isDisplayed()});
			}
		}
		return result;
	};
	auto previous = geometry();
#if XL_FRAME_ACCOUNT
	charge(_applyAccount.geometry);
#endif
	for (size_t pass = 0; pass < 4; ++pass) {
		_styles->invalidateStyles();
		_resolver->apply();
#if XL_FRAME_ACCOUNT
		charge(_applyAccount.style);
		++_applyAccount.passes;
#endif
		for (auto &node : _elements) {
			if (node) {
				if (auto layout = node->getSystemByType<LayoutSystem>()) {
					layout->apply();
				}
			}
		}
#if XL_FRAME_ACCOUNT
		charge(_applyAccount.layout);
#endif
		auto current = geometry();
		const bool stable = current == previous;
#if XL_FRAME_ACCOUNT
		charge(_applyAccount.geometry);
		_applyAccount.stable = stable;
#endif
		if (stable) { break; }
		previous = sp::move(current);
	}
}

void View::bindEvents(const BuildContext &context) {
	_action = context.action;
	_diagnostic = context.diagnostic;
	if (!getDocument()->getSystemByType<FormSystem>()) {
		getDocument()->addSystem(Rc<FormSystem>::create());
	}
	for (auto &node : _elements) {
		if (!node || node->getSystemByType<FormInputListener>()) {
			continue;
		}
		auto interactive = node->getComponent<InteractiveComponent>();
		auto flags = interactive && hasFlag(interactive->state, InteractiveState::Required)
				? FormFieldFlags::Required
				: FormFieldFlags::None;
		if (auto input = dynamic_cast<TextInput *>(node.get())) {
			addFormField(input, StringView(), flags);
		} else if (auto select = dynamic_cast<Select *>(node.get())) {
			addFormField(select, StringView(), flags);
		} else if (auto check = dynamic_cast<Checkbox *>(node.get())) {
			addFormField(check, StringView(), flags);
		} else if (auto button = dynamic_cast<Button *>(node.get())) {
			addFormButton(button, FormFieldRole::Field);
		}
	}
	for (auto &event : _events) {
		auto node = element(event.element);
		if (!node) {
			continue;
		}
		auto id = node->getName().str<Interface>();
		auto kind = event.kind.str<Interface>();
		auto run = [this, id, kind, operation = event.operation.str<Interface>(),
						   target = event.target.str<Interface>()] {
			auto keep = Rc<View>(this);
			if (operation == "focus") {
				focus(target);
			} else {
				dispatch(id, kind);
			}
		};
		if (kind == "activate") {
			if (auto button = dynamic_cast<Button *>(node)) {
				for (auto &system : button->getSystems()) {
					if (auto listener = dynamic_cast<InputListener *>(system.get())) {
						listener->setSwallowEvents(EventMaskTouch);
					}
				}
				button->setCallback(sp::move(run));
			} else {
				auto listener = node->addSystem(Rc<InputListener>::create());
				bool deferred = event.operation == "action";
				listener->addTapRecognizer(
						[this, node, deferred, run = sp::move(run)](const GestureTap &tap) {
					if (tap.event == GestureEvent::Activated) {
						if (auto director = node->getDirector(); deferred && director) {
							director->getApplication()->performOnAppThread(Function<void()>(run),
									this, true);
						} else {
							run();
						}
					}
					return true;
				}, InputTapInfo(1));
				_eventListeners.emplace_back(node, listener);
			}
		} else if (kind == "submit") {
			if (auto input = dynamic_cast<TextInput *>(node)) {
				input->setEnterCallback(sp::move(run));
			}
		} else if (auto number = dynamic_cast<NumberField *>(node)) {
			number->setValueCallback([run = sp::move(run)](double) { run(); });
		} else if (auto input = dynamic_cast<TextInput *>(node)) {
			input->setCallback([run = sp::move(run)](StringView) { run(); });
		} else if (auto select = dynamic_cast<Select *>(node)) {
			select->setChangeCallback([run = sp::move(run)](StringView) { run(); });
		} else if (auto check = dynamic_cast<Checkbox *>(node)) {
			check->setCallback([run = sp::move(run)](bool) { run(); });
		}
	}
}
void View::setNavigation(Function<void(const ElementRef &, StringView, StringView)> &&callback) {
	_navigation = sp::move(callback);
}
bool View::dispatch(StringView id, StringView kind) {
	if (!isActive()) {
		return false;
	}
	auto node = find(id);
	if (!node || (node->getComponent<InteractiveComponent>() && !isControlEnabled(node))) {
		return false;
	}
	for (auto &event : _events) {
		if (element(event.element) != node || event.kind != kind) {
			continue;
		}
		if (event.operation == "focus") {
			return focus(event.target);
		}
		if (event.operation == "action") {
			auto handled = _action
					&& _action(ActionEvent{ref(id), event.target.str<Interface>(),
						kind.str<Interface>()});
			if (!handled && _diagnostic) {
				_diagnostic(toString("Unhandled action ", event.target, " from ", id));
			}
			return handled;
		}
		if (_navigation) {
			_navigation(ref(id), event.operation, event.target);
			return true;
		}
		if (_diagnostic) {
			_diagnostic(toString("Navigation host required for ", id));
		}
		return false;
	}
	return false;
}
bool View::focus(StringView id) {
	auto node = find(id);
	if (!isActive() || !node
			|| (node->getComponent<InteractiveComponent>() && !isControlEnabled(node))
			|| !node->isDisplayed()) {
		return false;
	}
	if (auto field = node->getSystemByType<FormInputListener>()) {
		if (auto form = field->getForm()) {
			auto accepted = form->focusField(field);
			if (accepted) {
				if (auto input = dynamic_cast<TextInput *>(node)) {
					input->focus();
				} else if (auto select = dynamic_cast<Select *>(node)) {
					select->focus();
				}
			}
			return accepted;
		}
	}
	if (auto input = dynamic_cast<TextInput *>(node)) {
		input->focus();
		return true;
	}
	if (auto select = dynamic_cast<Select *>(node)) {
		select->focus();
		return true;
	}
	return false;
}
bool View::focusFirst() {
	for (auto &node : _elements) {
		if (auto field = node ? node->getSystemByType<FormInputListener>() : nullptr;
				field && field->isFocusable() && node->isDisplayed()) {
			if (focus(node->getName())) {
				return true;
			}
		}
	}
	return false;
}
String View::focusedElement() const {
	for (auto &node : _elements) {
		if (!node) {
			continue;
		}
		if (auto field = node->getSystemByType<FormInputListener>(); field && field->isFocused()) {
			return node->getName().str<Interface>();
		}
		if (auto input = dynamic_cast<TextInput *>(node.get()); input && input->isFocused()) {
			return node->getName().str<Interface>();
		}
		if (auto select = dynamic_cast<Select *>(node.get()); select && select->isFocused()) {
			return node->getName().str<Interface>();
		}
	}
	return String();
}
void View::setActive(bool value) {
	_active = value && _live;
	if (!_active) {
		for (auto &node : _elements) {
			if (auto input = dynamic_cast<TextInput *>(node.get())) {
				input->blur();
			}
			if (auto select = dynamic_cast<Select *>(node.get())) {
				select->blur();
			}
		}
	}
}

Rc<View> Project::build(PageId id, const BuildContext &context) const {
	if (!context.prepare(resources, fonts)) {
		return nullptr;
	}
	for (auto &page : pages) {
		if (page.id == id && page.factory) {
			auto view = page.factory(context);
			if (view) {
				view->bindEvents(context);
			}
			return view;
		}
	}
	context.error(toString("Unknown page ", id));
	return nullptr;
}

class RasterImage : public basic2d::Sprite {
public:
	bool init(const FileInfo &file) {
		if (!Sprite::init()) {
			return false;
		}
		_path = file.path.str<Interface>();
		_file = FileInfo(_path, file.category, file.flags);
		bitmap::ImageInfo info;
		auto bytes = filesystem::readIntoMemory<Interface>(file);
		if (!bitmap::getImageInfo(bytes, info)) {
			return false;
		}
		setContentSize(Size2(info.width, info.height));
		return true;
	}
	void handleEnter(Scene *scene) override {
		Sprite::handleEnter(scene);
		if (auto director = getDirector()) {
			auto texture = director->getResourceCache()->addExternalImage(
					toString("generated-image:", toInt(_file.category), ':', _file.path),
					core::ImageInfo(core::ImageFormat::R8G8B8A8_UNORM, core::ImageUsage::Sampled),
					_file, TimeInterval(), TemporaryResourceFlags::CompileWhenAdded);
			setTexture(sp::move(texture));
		}
	}
	String _path;
	FileInfo _file{StringView(), FileCategory::Embedded};
};

Rc<Node> makeImage(const BuildContext &context, StringView path, bool vectorImage) {
	auto file = context.file(path);
	if (vectorImage) {
		return Rc<basic2d::VectorSprite>::create(file);
	}
	return Rc<RasterImage>::create(file);
}

void configureTextInput(TextInput *input, StringView value, StringView placeholder,
		TextInputType type, TextInputPasswordMode password, const TextInputHints &hints,
		bool enabled, bool readOnly, bool hasLimit, size_t limit) {
	input->setInputType(type);
	input->setPasswordMode(password);
	input->setInputHints(hints);
	input->setPlaceholder(placeholder);
	input->setReadOnly(readOnly);
	input->setEnabled(enabled);
	if (hasLimit) {
		input->setMaxCharsLimit(limit);
	}
	input->setText(value);
}

} // namespace stappler::xenolith::ui::generated
