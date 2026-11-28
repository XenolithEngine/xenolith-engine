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

#include "template/GeneratedLayout.h"
#if defined(XL_UIGEN_NAVIGATION)
#include "navigation.gen.h"
#elif defined(XL_UIGEN_MINIMAL)
#include "minimal.gen.h"
#else
#include "controls.gen.h"
#endif
#include "XLDirector.h"
#include "XLAppThread.h"
namespace STAPPLER_VERSIONIZED stappler::xenolith::app {
bool GeneratedLayout::init() { return TestLayout::init(); }
void GeneratedLayout::setTestInfo(const TestInfo &info) {
	TestLayout::setTestInfo(info);
	setCaption(StringView(), StringView());
}
void GeneratedLayout::handleEnter(Scene *scene) {
	TestLayout::handleEnter(scene);
	if (_view) {
		return;
	}
#ifdef XL_UIGEN_MINIMAL
	buildPage("home");
#else
	buildPage("controls");
#endif
}
bool GeneratedLayout::buildPage(StringView id) {
	if (_view) {
		_view->getDocument()->removeFromParent();
		_view = nullptr;
	}
	auto app = _director->getApplication();
	auto controller = app->getExtension<font::FontController>();
	ui::generated::FactoryRegistry factories;
	factories.emplace("extension", [] { return Rc<ui::Panel>::create(); });
	ui::generated::BuildContext context;
	context.fontController = controller;
	context.factories = &factories;
#if defined(XL_UIGEN_NAVIGATION)
	auto &project = ui::generated::examples::navigation();
#elif defined(XL_UIGEN_MINIMAL)
	auto &project = ui::generated::examples::minimal();
#else
	auto &project = ui::generated::examples::controls();
#endif
	controller->extend(app, [&](font::FontController::Builder &builder) {
		context.fonts = &builder;
		return context.prepare(project.resources, project.fonts);
	});
	context.fonts = nullptr;
	_view = project.build(id, context);
	if (_view) {
		addChild(_view->getDocument());
		_view->apply(_contentSize);
	}
	return bool(_view);
}
void GeneratedLayout::handleContentSizeDirty() {
	TestLayout::handleContentSizeDirty();
	if (_view) {
		_view->apply(_contentSize);
	}
}
void GeneratedLayout::cleanup() {
	if (_view) { _view->dispose(); }
	TestLayout::cleanup();
}
Value GeneratedLayout::state() const {
	Value result;
	if (!_view) {
		return result;
	}
	for (auto id : {"screen", "percent", "half", "rest", "rich", "go", "field", "secret",
			 "multiline", "zero", "check", "choice", "number", "image", "raster", "scroller",
			 "first", "second", "custom", "action", "scroll-text", "grid", "grid-fixed",
			 "grid-bounded", "opacity-group", "opacity-text", "home-root", "form-root", "workspace",
			 "system-rail", "settings-form", "device-name", "name-label", "apply", "open-form",
			 "replace-form", "open-confirm", "rail-home", "form-confirm", "form-back",
			 "confirmation-root", "scrim-close", "dialog", "dialog-close", "dialog-back", "title",
			 "eyebrow", "description", "card", "card-title", "card-text", "footer", "actions",
			 "brand"}) {
		auto node = _view->find(id);
		if (!node) {
			continue;
		}
		auto origin = node->convertToWorldSpace(Vec2::ZERO);
		auto size = node->getContentSize();
		Value item;
		item.setDouble(origin.x, "x");
		item.setDouble(_contentSize.height - origin.y - size.height, "y");
		item.setDouble(size.width, "width");
		item.setDouble(size.height, "height");
		item.setInteger(node->getLocalZOrder().get(), "z");
		if (auto label = dynamic_cast<basic2d::Label *>(node)) {
			item.setString(label->getString8().str<Interface>(), "text");
			bool overflow = label->isOverflow();
			if (label->getLinesCount()) {
				auto last = label->getLine(uint32_t(label->getLinesCount() - 1));
				overflow = overflow || float(last.pos) > size.height + 1.0f;
			}
			item.setBool(overflow, "overflow");
			item.setInteger(label->getCharsCount(), "glyphs");
			item.setInteger(label->getStyles().size(), "ranges");
		}
		result.setValue(move(item), id);
	}
	return result;
}
void GeneratedLayout::registerCommands() {
	addCommand("page", "Build a fixture page in isolation",
			[this](Value &&args) { return Value(buildPage(args.getString("id"))); });
	addCommand("state", "Generated source geometry", [this](Value &&) { return state(); });
	addCommand("focus", "Focus a generated field", [this](Value &&args) {
		if (_view) {
			if (auto input = _view->find<ui::TextInput>(args.getString("id"))) {
				input->focus();
			}
		}
		return Value(true);
	});
}
} // namespace stappler::xenolith::app
