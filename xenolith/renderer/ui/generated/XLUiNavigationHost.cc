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

#include "XLUiNavigationHost.h"
#include "XL2dSceneLayout.h"
#include "XLUiFormSystem.h"
#include "XLDynamicStateSystem.h"
#include "XLInputDispatcher.h"
#include "XLAppThread.h"
#include "XLDirector.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::ui::generated {

class NavigationFocus : public FocusGroup {
public:
	bool init(uint32_t priority) {
		if (!FocusGroup::init()) {
			return false;
		}
		_priority = priority;
		setFlags(Flags::Exclusive | Flags::Propagate);
		setEventMask(EventMaskTouch | EventMaskKeyboard);
		return true;
	}
	bool canHandleEvent(const InputEvent &event) override {
		return FocusGroup::canHandleEvent(event)
				&& (!event.data.hasLocation()
						|| (_owner && _owner->isTouchedAsDrawn(event.currentLocation)
								&& _owner->getParent()
								&& _owner->getParent()->isTouchedAsDrawn(event.currentLocation)));
	}
};
class NavigationBarrierRecognizer : public GestureRecognizer {
public:
	bool init() override {
		if (!GestureRecognizer::init()) {
			return false;
		}
		_eventMask = EventMaskTouch | EventMaskKeyboard;
		return true;
	}

protected:
	InputEventState addEvent(const InputEvent &, float) override {
		return InputEventState::Processed;
	}
	InputEventState renewEvent(const InputEvent &, float) override {
		return InputEventState::Processed;
	}
	InputEventState removeEvent(const InputEvent &, bool, float) override {
		return InputEventState::Processed;
	}
};
class NavigationBarrier : public InputListener {
public:
	bool init() {
		if (!InputListener::init(-1)) {
			return false;
		}
		// The exclusive group scopes input; this fallback preserves contacts without cancelling controls.
		addRecognizer(Rc<NavigationBarrierRecognizer>::create());
		return true;
	}
};
class NavigationLayout : public basic2d::SceneLayout2d {
public:
	bool init(Rc<View> value, const PageDescriptor &page, uint32_t priority) {
		if (!SceneLayout2d::init()) {
			return false;
		}
		view = sp::move(value);
		mount = page.mount.str<Interface>();
		capture = page.capture.str<Interface>();
		setDecorationMask(DecorationMask::None);
		setLayoutName(page.id);
		clip = addSystem(Rc<DynamicStateSystem>::create());
		clip->enableScissor();
		if (!mount.empty()) {
			gate = addChild(Rc<Node>::create(), ZOrder(0));
			gate->addSystem(Rc<NavigationFocus>::create(priority));
			gate->addSystem(Rc<DynamicStateSystem>::create())->enableScissor();
			gate->addSystem(Rc<NavigationBarrier>::create());
			gate->addChild(view->getDocument(), ZOrder(1));
		} else {
			addChild(view->getDocument());
		}
		return true;
	}
	~NavigationLayout() { view->dispose(); }
	void layoutView() {
		view->apply(getContentSize());
		if (gate) {
			gate->setAnchorPoint(Anchor::BottomLeft);
			gate->setPosition(Vec2::ZERO);
			gate->setContentSize(getContentSize());
			view->getDocument()->setPosition(Vec2::ZERO);
			if (capture == "surface") {
				auto root = view->getRoot();
				auto box = Rect(convertToNodeSpace(root->convertToWorldSpace(Vec2::ZERO)),
						root->getContentSize());
				gate->setPosition(box.origin);
				gate->setContentSize(box.size);
				view->getDocument()->setPosition(-box.origin);
			}
		}
	}
	void cancel() {
		if (auto director = getDirector()) {
			director->getInputDispatcher()->cancelEventsForNode(this);
		}
	}
	Rc<View> view;
	String mount;
	String capture;
	String restore;
	String savedFocus;
	Node *gate = nullptr;
	DynamicStateSystem *clip = nullptr;
};
static NavigationLayout *navigationLayout(basic2d::SceneLayout2d *layout) {
	return dynamic_cast<NavigationLayout *>(layout);
}
static NavigationLayout *navigationTop(const Vector<Rc<basic2d::SceneLayout2d>> &layouts) {
	for (auto it = layouts.rbegin(); it != layouts.rend(); ++it) {
		if (auto item = navigationLayout(it->get())) { return item; }
	}
	return nullptr;
}
static size_t navigationCount(const Vector<Rc<basic2d::SceneLayout2d>> &layouts) {
	size_t count = 0;
	for (auto &layout : layouts) { count += navigationLayout(layout) != nullptr; }
	return count;
}
NavigationHost::~NavigationHost() { shutdown(); }
const PageDescriptor *NavigationHost::descriptor(StringView id) const {
	for (auto &page : _project->pages) {
		if (page.id == id) {
			return &page;
		}
	}
	return nullptr;
}
bool NavigationHost::init(const Project &project, const BuildContext &context, PageId direct,
		NavigationOptions options) {
	if (!SceneContent2d::init() || !options.maxPages || !options.maxOverlays) {
		return false;
	}
	_project = &project;
	_options = options;
	_context = context;
	_fontController = context.fontController;
	_context.fontController = _fontController.get();
	if (context.factories) {
		_factories = *context.factories;
		_context.factories = &_factories;
	}
	if (!context.prepare(project.resources, project.fonts)) {
		return false;
	}
	_context.fonts = nullptr;
	_context._fontsPrepared = true;
	_context.action = [this, handler = context.action](const ActionEvent &event) {
		auto keep = Rc<NavigationHost>(this);
		auto handled = handler && handler(event);
		record({"action", event.action, event.source}, handled,
				handled ? StringView() : StringView("unhandled"));
		_trace.back().setString(event.kind, "kind");
		return handled;
	};
	auto initial = direct.empty() ? project.entry : direct;
	auto page = descriptor(initial);
	if (!page || page->kind != "page") {
		context.error("Entry must name an ordinary page");
		return false;
	}
	return execute(NavigationRequest{"push", initial.str<Interface>(), {}});
}
View *NavigationHost::getOrdinaryView() const {
	auto item = navigationTop(_layouts);
	return item ? item->view.get() : nullptr;
}
View *NavigationHost::getCurrentView() const {
	auto item = navigationTop(_overlays);
	return item ? item->view.get() : getOrdinaryView();
}
View *NavigationHost::resolve(const ElementRef &ref) const {
	for (auto &page : _layouts) {
		if (auto item = navigationLayout(page); item && item->view->find(ref)) {
			return item->view.get();
		}
	}
	for (auto &page : _overlays) {
		if (auto item = navigationLayout(page); item && item->view->find(ref)) {
			return item->view.get();
		}
	}
	return nullptr;
}
void NavigationHost::request(NavigationRequest request) {
	if (_closed) {
		return;
	}
	_pending.emplace_back(sp::move(request));
	if (!_queued && getDirector()) {
		_queued = true;
		getDirector()->getApplication()->performOnAppThread([this] { flush(); }, this, true);
	}
}
void NavigationHost::flush() {
	_queued = false;
	auto requests = sp::move(_pending);
	_pending.clear();
	String previous, target;
	for (auto &request : requests) {
		if (_closed) {
			break;
		}
		if ((request.operation == "push" || request.operation == "open-overlay")
				&& request.operation == previous && request.target == target) {
			continue;
		}
		previous.clear();
		target.clear();
		if (request.source.generation) {
			auto source = resolve(request.source);
			if (!source || !source->isActive()) {
				record(request, false, "stale-source");
				continue;
			}
		}
		auto result = execute(request);
		if (result) {
			previous = request.operation;
			target = request.target;
		}
		record(request, result, result ? StringView() : StringView("refused"));
	}
}
void NavigationHost::shutdown() {
	if (_closed) {
		return;
	}
	_closed = true;
	_pending.clear();
	auto overlays = _overlays;
	for (auto &layout : overlays) {
		if (auto item = navigationLayout(layout)) {
			item->cancel();
			item->view->dispose();
		}
	}
	for (auto &layout : _layouts) {
		auto item = navigationLayout(layout);
		item->cancel();
		item->view->dispose();
	}
}
void NavigationHost::cleanup() {
	// View disposal needs the controls' systems before recursive node cleanup removes them.
	shutdown();
	SceneContent2d::cleanup();
}
bool NavigationHost::handleBackButton() {
	request({"back", {}, {}});
	return true;
}
void NavigationHost::handleContentSizeDirty() { SceneContent2d::handleContentSizeDirty(); }
void NavigationHost::updateLayoutNode(basic2d::SceneLayout2d *layout) {
	auto item = navigationLayout(layout);
	if (!item) {
		SceneContent2d::updateLayoutNode(layout);
		return;
	}
	Rect box(Vec2::ZERO, _contentSize);
	if (!item->mount.empty()) {
		auto view = getOrdinaryView();
		auto mount = view ? view->find(item->mount) : nullptr;
		if (mount) {
			auto world = mount->convertToWorldSpace(Vec2::ZERO);
			box = Rect(convertToNodeSpace(world), mount->getContentSize());
		}
	}
	item->setAnchorPoint(Anchor::BottomLeft);
	item->setPosition(box.origin);
	item->setContentSize(box.size);
	item->layoutView();
}
void NavigationHost::refreshActivity() {
	for (auto &layout : _layouts) {
		auto item = navigationLayout(layout);
		item->view->setActive(layout == _layouts.back());
	}
	for (auto &layout : _overlays) {
		if (auto item = navigationLayout(layout)) { item->view->setActive(true); }
	}
}
bool NavigationHost::execute(const NavigationRequest &request) {
	auto op = StringView(request.operation);
	if (_closed) {
		return false;
	}
	auto close = [this] {
		auto layout = _overlays.back();
		auto item = navigationLayout(layout);
		if (!item) {
			if (!layout->handleBackButton()) { popOverlay(layout); }
			return;
		}
		auto restore = item->restore;
		item->cancel();
		item->view->dispose();
		popOverlay(item);
		refreshActivity();
		if (auto current = getCurrentView()) {
			current->focus(restore);
		}
	};
	if (op == "back" || op == "close-overlay") {
		if (!_overlays.empty()) {
			close();
			return true;
		}
		if (op == "back" && _layouts.size() > 1) {
			auto item = navigationLayout(_layouts.back());
			item->cancel();
			item->view->dispose();
			popLayout(item);
			refreshActivity();
			if (auto current = getCurrentView()) {
				current->focus(navigationLayout(_layouts.back())->savedFocus);
			}
		}
		return true;
	}
	if (op == "home" && _overlays.empty() && _layouts.size() == 1
			&& getOrdinaryView()->getPageId() == _project->home) {
		return true;
	}
	if (op != "push" && op != "replace" && op != "home" && op != "open-overlay") {
		return false;
	}
	auto id = op == "home" ? _project->home : StringView(request.target);
	auto page = descriptor(id);
	if (!page || (page->kind == "overlay") != (op == "open-overlay")
			|| (op == "push" && _layouts.size() >= _options.maxPages)
			|| (op == "open-overlay" && navigationCount(_overlays) >= _options.maxOverlays)) {
		return false;
	}
	if (op == "open-overlay" && (!getOrdinaryView() || !getOrdinaryView()->find(page->mount))) {
		return false;
	}
	auto view = _project->build(id, _context);
	if (!view) {
		_context.error(toString("Cannot construct page ", id));
		return false;
	}
	view->setNavigation([this](const ElementRef &source, StringView operation, StringView target) {
		this->request({operation.str<Interface>(), target.str<Interface>(), source});
	});
	auto layout =
			Rc<NavigationLayout>::create(sp::move(view), *page, uint32_t(100 + navigationCount(_overlays)));
	if (!layout) {
		return false;
	}
	if (auto current = getCurrentView()) {
		auto item = navigationTop(_overlays);
		if (!item) { item = navigationTop(_layouts); }
		item->savedFocus = current->focusedElement();
		layout->restore = request.source.id.empty() ? item->savedFocus : request.source.id;
		item->cancel();
		current->setActive(false);
	}
	if (op == "open-overlay") {
		pushOverlay(layout);
	} else {
		while (!_overlays.empty()) { close(); }
		if (op == "home") {
			for (auto &old : _layouts) { navigationLayout(old)->view->dispose(); }
			replaceLayout(layout);
		} else if (op == "replace" && !_layouts.empty()) {
			navigationLayout(_layouts.back())->view->dispose();
			replaceTopLayout(layout);
		} else {
			pushLayout(layout);
		}
	}
	refreshActivity();
	if (op == "open-overlay") {
		layout->view->focusFirst();
	}
	return true;
}
Value NavigationHost::state() const {
	Value state;
	Value pages(Value::Type::ARRAY), overlays(Value::Type::ARRAY);
	for (auto &layout : _layouts) { pages.addString(navigationLayout(layout)->view->getPageId()); }
	for (auto &layout : _overlays) {
		if (auto item = navigationLayout(layout)) { overlays.addString(item->view->getPageId()); }
	}
	state.setValue(sp::move(pages), "pages");
	state.setValue(sp::move(overlays), "overlays");
	if (auto view = getCurrentView()) {
		state.setInteger(view->getGeneration(), "generation");
	}
	return state;
}
void NavigationHost::record(const NavigationRequest &request, bool handled, StringView reason) {
	auto entry = state();
	entry.setString(request.operation, "operation");
	entry.setString(request.target, "target");
	entry.setString(request.source.id, "source");
	entry.setInteger(request.source.generation, "sourceGeneration");
	entry.setBool(handled, "handled");
	if (!reason.empty()) {
		entry.setString(reason, "reason");
	}
	if (_trace.size() == 1'024) {
		_trace.erase(_trace.begin());
	}
	_trace.emplace_back(sp::move(entry));
}
} // namespace stappler::xenolith::ui::generated
