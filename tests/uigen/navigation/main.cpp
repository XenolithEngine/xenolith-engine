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

#include "SPCommon.h"
#include "navigation.gen.h"
#include "XLUiNavigationHost.h"
#include "XLUiFormInputListener.h"
#include "XL2dSceneLayout.h"
using namespace stappler;
using namespace stappler::xenolith;
using namespace stappler::xenolith::ui;
using namespace stappler::xenolith::ui::generated;
int main(int argc, const char *argv[]) {
	return perform_main(argc, argv, [&] {
		int checks = 0, failures = 0;
		auto check = [&](bool value, StringView name) {
			++checks;
			failures += !value;
			sprt::cout << (value ? "[ OK ] " : "[FAIL] ") << name << '\n';
		};
		BuildContext context;
		xenolith::font::FontController::Builder fonts("Navigation");
		context.fonts = &fonts;
		Vector<String> errors;
		Vector<ActionEvent> actions;
		context.diagnostic = [&](StringView value) { errors.emplace_back(value.str<Interface>()); };
		context.action = [&](const ActionEvent &event) {
			actions.emplace_back(event);
			return event.action == "form.apply";
		};
		auto &project = examples::navigation();
		auto host = Rc<NavigationHost>::create(project, context);
		check(bool(host), "navigation host builds entry");
		if (!host) {
			return 1;
		}
		host->setContentSize(Size2(1'024, 600));
		auto nav = [&](StringView op, StringView target = StringView(),
						   ElementRef source = ElementRef{}) {
			host->request({op.str<Interface>(), target.str<Interface>(), source});
			host->flush();
		};
		auto count = [&](StringView key) { return host->state().getArray(key).size(); };
		auto home = Rc<View>(host->getCurrentView());
		auto first = home->getGeneration();
		nav("back");
		check(host->getCurrentView()->getGeneration() == first, "back on sole entry is no-op");
		nav("close-overlay");
		check(count("overlays") == 0, "close without overlay is no-op");
		home->dispatch("open-form", "activate");
		check(count("pages") == 1, "activation queues navigation after dispatch");
		host->flush();
		check(count("pages") == 2 && host->getCurrentView()->getPageId() == "form",
				"declared activation pushes page");
		auto form = Rc<View>(host->getCurrentView());
		auto ref = form->ref("device-name");
		check(!home->isActive() && form->isActive(), "hidden page stops generated event dispatch");
		check(!home->dispatch("open-form", "activate"), "hidden callback is ignored");
		auto field = form->find<TextInput>("device-name");
		if (!field) {
			return 1;
		}
		field->setText("retained draft");
		form->dispatch("apply", "activate");
		check(actions.size() == 1 && actions.back().action == "form.apply"
						&& actions.back().source.generation == form->getGeneration(),
				"native action carries checked source generation");
		auto popup = Rc<basic2d::SceneLayout2d>::create();
		host->pushOverlay(popup);
		check(count("overlays") == 0 && host->getCurrentView() == form.get()
						&& host->resolve(ref) == form.get(),
				"native popup keeps the generated page and references addressable");
		form->dispatch("apply", "activate");
		check(actions.size() == 2 && host->getTrace().back().getArray("overlays").empty(),
				"action trace excludes native popup layouts");
		nav("back");
		check(host->getOverlays().empty() && host->getCurrentView() == form.get(),
				"back dismisses a native overlay before navigating the generated page");
		nav("open-overlay", "confirm", form->ref("form-confirm"));
		check(count("overlays") == 1 && host->getCurrentView()->getPageId() == "confirm",
				"overlay opens in declared mount");
		check(field->getText() == "retained draft" && host->resolve(ref) == form.get(),
				"overlay retains bound draft and reference");
		auto overlay = Rc<View>(host->getCurrentView());
		auto oldOverlay = overlay->ref("dialog-close");
		host->pushOverlay(popup);
		check(count("overlays") == 1 && host->getCurrentView() == overlay.get(),
				"native popup above a generated overlay preserves its identity");
		nav("back");
		check(count("overlays") == 1 && host->getCurrentView() == overlay.get(),
				"back from native popup preserves the generated overlay");
		nav("open-overlay", "confirm");
		check(count("overlays") == 2, "separate dispatch may nest same overlay");
		nav("back");
		check(count("overlays") == 1, "back closes only top overlay");
		nav("close-overlay");
		check(count("overlays") == 0 && host->getCurrentView() == form.get(),
				"close returns same ordinary instance");
		check(!overlay->isLive() && !overlay->find(oldOverlay) && !host->resolve(oldOverlay),
				"disposed held view invalidates references");
		host->request({"push", "home", {}});
		host->request({"push", "home", {}});
		host->flush();
		check(count("pages") == 3, "duplicate push coalesces within one dispatch turn");
		nav("back");
		check(host->getCurrentView() == form.get() && field->getText() == "retained draft",
				"back restores retained field draft");
		nav("replace", "home");
		check(count("pages") == 2 && !form->isLive() && !host->resolve(ref),
				"replace disposes only top page");
		auto before = host->getCurrentView()->getGeneration();
		nav("push", "form", ref);
		check(count("pages") == 2 && host->getTrace().back().getString("reason") == "stale-source",
				"late source cannot navigate new instance");
		nav("push", "missing");
		check(host->getCurrentView()->getGeneration() == before,
				"unknown target retains current instance");
		nav("push", "confirm");
		check(host->getCurrentView()->getGeneration() == before,
				"kind mismatch retains current instance");
		nav("home");
		check(count("pages") == 1 && host->getCurrentView()->getPageId() == "home",
				"home clears history");
		auto sole = host->getCurrentView()->getGeneration();
		nav("home");
		check(host->getCurrentView()->getGeneration() == sole, "sole home remains same instance");
		auto direct = Rc<NavigationHost>::create(project, context, "form");
		check(direct && direct->getCurrentView()->getPageId() == "form",
				"direct ordinary entry builds");
		direct->request({"back", {}, {}});
		direct->flush();
		check(direct->getLayoutsCount() == 1, "back on direct entry stays within project");
		check(!Rc<NavigationHost>::create(project, context, "confirm"),
				"overlay cannot be direct entry");
		auto limited =
				Rc<NavigationHost>::create(project, context, "home", NavigationOptions{1, 1});
		limited->setContentSize(Size2(1'024, 600));
		limited->request({"push", "form", {}});
		limited->flush();
		check(limited->getLayoutsCount() == 1 && !limited->getTrace().back().getBool("handled"),
				"page depth limit refuses without mutation");
		limited->request({"open-overlay", "confirm", {}});
		limited->flush();
		limited->request({"open-overlay", "confirm", {}});
		limited->flush();
		check(limited->getOverlays().size() == 1 && !limited->getTrace().back().getBool("handled"),
				"overlay depth limit refuses without mutation");
		Vector<PageDescriptor> badPages(project.pages.begin(), project.pages.end());
		badPages[1].factory = [](const BuildContext &) -> Rc<View> { return nullptr; };
		auto bad = project;
		bad.pages = badPages;
		auto broken = Rc<NavigationHost>::create(bad, context);
		auto kept = broken->getCurrentView()->getGeneration();
		broken->request({"push", "form", {}});
		broken->flush();
		check(broken->getCurrentView()->getGeneration() == kept && broken->getLayoutsCount() == 1,
				"factory failure preserves old stack");
		for (size_t i = 0; i < 30; ++i) {
			nav("open-overlay", "confirm");
			nav("close-overlay");
		}
		check(host->getChildren().size() == 1 && host->getOverlays().empty(),
				"repeated overlays leave no extra layouts");
		FactoryRegistry factories;
		factories.emplace("extension", [] { return Rc<Panel>::create(); });
		context.factories = &factories;
		auto controls = project.build("controls", context);
		check(bool(controls), "event fixture constructs with native controls");
		if (!controls) {
			return 1;
		}
		actions.clear();
		auto number = controls->find<NumberField>("number");
		number->setText("-");
		check(actions.empty(), "incomplete numeric draft emits no accepted change");
		number->setText("7");
		check(actions.size() == 1 && actions.back().kind == "change"
						&& actions.back().source.id == "number",
				"accepted number invokes generated change binding");
		controls->dispatch("number", "submit");
		check(actions.size() == 2 && actions.back().kind == "submit",
				"submit remains distinct from change");
		auto checkbox = controls->find<Checkbox>("check");
		checkbox->setChecked(false);
		check(actions.size() == 3 && actions.back().source.id == "check",
				"checkbox native update emits change");
		auto choice = controls->find<Select>("choice");
		choice->setValue("first");
		check(actions.size() == 4 && actions.back().source.id == "choice",
				"select native update emits change");
		choice->setValue("first");
		check(actions.size() == 4, "unchanged native value does not repeat event");
		check(!controls->dispatch("action", "activate") && actions.size() == 5 && !errors.empty(),
				"unhandled action reports a diagnostic");
		controls->find<Button>("action")->setEnabled(false);
		check(!controls->dispatch("action", "activate") && actions.size() == 5,
				"disabled source does not invoke application action");
		auto oldControl = controls->ref("number");
		controls->dispose();
		number->setValue(8);
		check(actions.size() == 5 && !controls->find(oldControl),
				"held disposed control has no generated callbacks or resolvable ref");
		host->request({"push", "form", ref});
		host->request({"push", "form", {}});
		host->flush();
		check(host->getCurrentView()->getPageId() == "form",
				"stale request cannot coalesce a following valid request");
		host->pushOverlay(popup);
		host->shutdown();
		check(!host->getCurrentView()->isLive(), "shutdown invalidates active view");
		auto exiting = Rc<NavigationHost>::create(project, context, "form");
		auto retained = Rc<View>(exiting->getCurrentView());
		exiting->cleanup();
		check(!retained->isLive(), "node cleanup disposes views before removing control systems");
		exiting = nullptr;
		retained->dispose();
		check(!retained->dispatch("apply", "activate"), "held cleaned view cannot dispatch actions");
		sprt::cout << checks << " checks, " << failures << " failures\n";
		return failures ? 1 : 0;
	});
}
