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

#include "template/NavigationStand.h"
#if defined(XL_UIGEN_NAVIGATION)
#include "navigation.gen.h"
#elif defined(XL_UIGEN_MINIMAL)
#include "minimal.gen.h"
#else
#include "controls.gen.h"
#endif
#include "XLAppThread.h"
#include "XLSceneInspector.h"
#include "XLAction.h"
#include "XLDirector.h"
#include "XLUiFormSystem.h"
#include "XLInputDispatcher.h"
namespace STAPPLER_VERSIONIZED stappler::xenolith::app {
Rc<ui::generated::NavigationHost> makeNavigationStand(AppThread *app) {
	Rc<ui::generated::NavigationHost> host;
	auto controller = app->getExtension<font::FontController>();
	controller->extend(app, [&](font::FontController::Builder &builder) {
		ui::generated::BuildContext context;
		context.fonts = &builder;
		context.fontController = controller;
		ui::generated::FactoryRegistry factories;
		factories.emplace("extension", [] { return Rc<ui::Panel>::create(); });
		context.factories = &factories;
		context.action = [](const ui::generated::ActionEvent &event) {
			return event.action == "form.apply" || event.action == "apply"
					|| event.action == "field.change" || event.action == "field.submit";
		};
		context.diagnostic = [](StringView message) {
			log::source().warn("UiNavigation", message);
		};
#if defined(XL_UIGEN_NAVIGATION)
		auto &project = ui::generated::examples::navigation();
#elif defined(XL_UIGEN_MINIMAL)
		auto &project = ui::generated::examples::minimal();
#else
		auto &project = ui::generated::examples::controls();
#endif
		auto direct = ::getenv("XL_UIGEN_ENTRY");
		host = Rc<ui::generated::NavigationHost>::create(project, context,
				direct ? StringView(direct) : StringView());
		return bool(host);
	});
	if (host) {
		host->runAction(Rc<RenderContinuously>::create());
	}
	return host;
}
void registerNavigationStand(ui::generated::NavigationHost *host) {
	auto command = [&](StringView name, Function<Value(const Value &)> &&fn) {
		inspector::addCommand(host, name, "Generated navigation fixture",
				[fn = sp::move(fn)](Value &&args, Function<void(Value &&)> &&done) {
			done(fn(sp::move(args)));
		});
	};
	command("uigen-nav.state", [host](const Value &) {
		auto state = host->state();
		state.setInteger(host->getChildren().size(), "children");
		if (auto director = host->getDirector()) {
			state.setBool(director->getTextInputManager()->isEnabled(), "inputEnabled");
			state.setInteger(director->getTextInputManager()->getRequestSerial(), "serial");
			state.setInteger(director->getInputDispatcher()->getActiveEvents().size(),
					"activeEvents");
		}
		state.setString(host->getCurrentView()->focusedElement(), "focused");
		Function<bool(Node *)> ready;
		ready = [&](Node *node) {
			if (!node->isVisible() || !node->isDisplayed()) {
				return true;
			}
			if (auto label = dynamic_cast<basic2d::Label *>(node);
					label && !label->getString().empty() && !label->getCharsCount()) {
				return false;
			}
			for (auto &child : node->getChildren()) {
				if (!ready(child)) {
					return false;
				}
			}
			return true;
		};
		state.setBool(ready(host->getCurrentView()->getDocument()), "fontsReady");
		return state;
	});
	command("uigen-nav.trace", [host](const Value &) {
		Value result(Value::Type::ARRAY);
		for (auto &item : host->getTrace()) { result.addValue(item); }
		return result;
	});
	command("uigen-nav.request", [host](const Value &args) {
		ui::generated::ElementRef source{uint64_t(args.getInteger("generation")),
			args.getString("source")};
		host->request({args.getString("operation"), args.getString("target"), source});
		return Value(true);
	});
	command("uigen-nav.elements", [host](const Value &) {
		Value result;
		auto view = host->getCurrentView();
		for (auto id : {"open-form", "replace-form", "open-confirm", "rail-home", "form-confirm",
				 "form-back", "name-label", "device-name", "apply", "dialog-close", "dialog-back",
				 "scrim-close", "workspace", "confirmation-root", "surface-root", "surface-close",
				 "field", "check", "choice", "number", "multiline", "action",
				 "anonymous-check-label"}) {
			auto node = view->find(id);
			if (StringView(id) == "anonymous-check-label") {
				for (auto &event : view->getEvents()) {
					if (event.operation == "focus" && event.target == "check") {
						node = view->element(event.element);
					}
				}
			}
			if (!node) {
				node = host->getOrdinaryView()->find(id);
			}
			if (!node) {
				continue;
			}
			auto origin = node->convertToWorldSpace(Vec2::ZERO);
			auto size = node->getContentSize();
			Value box;
			box.setDouble(origin.x, "x");
			box.setDouble(host->getContentSize().height - origin.y - size.height, "y");
			box.setDouble(size.width, "width");
			box.setDouble(size.height, "height");
			auto drawn = node->getModelTransform().transformPoint(Vec2::ZERO);
			box.setDouble(drawn.x, "drawnX");
			box.setDouble(drawn.y, "drawnY");
			box.setBool(node->isTouchedAsDrawn(origin + Vec2(size.width / 2, size.height / 2)),
					"hitDrawn");
			result.setValue(sp::move(box), id);
		}
		return result;
	});
	command("uigen-nav.controls", [host](const Value &) {
		Value result;
		if (auto checkbox = host->getCurrentView()->find<ui::Checkbox>("check")) {
			result.setBool(checkbox->isChecked(), "checked");
		}
		return result;
	});
	command("uigen-nav.field", [host](const Value &args) {
		Value result;
		auto view = host->getOrdinaryView();
		auto field = view->find<ui::TextInput>("device-name");
		if (field) {
			if (args.getBool("focus")) {
				view->focus("device-name");
			}
			if (args.hasValue("text")) {
				field->setText(args.getString("text"));
			}
			result.setString(field->getText().str<Interface>(), "text");
			result.setBool(field->isFocused(), "focused");
			if (auto director = host->getDirector()) {
				auto manager = director->getTextInputManager();
				result.setInteger(manager->getRequestSerial(), "serial");
				result.setBool(manager->isEnabled(), "inputEnabled");
			}
			result.setInteger(view->getGeneration(), "generation");
		}
		return result;
	});
}
} // namespace stappler::xenolith::app
