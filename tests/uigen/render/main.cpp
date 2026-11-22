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
#include "minimal.gen.h"
#include "XLUiLayoutSystem.h"
#include "XLUiSourceStyle.h"
#include "SPFilesystem.h"

using namespace stappler;
using namespace stappler::xenolith;
using namespace stappler::xenolith::ui;
using namespace stappler::xenolith::ui::generated;

int main(int argc, const char *argv[]) {
	return perform_main(argc, argv, [&] {
		int failures = 0;
		int checks = 0;
		auto check = [&](bool value, StringView name) {
			++checks;
			if (!value) {
				++failures;
			}
			sprt::cout << (value ? "[ OK ] " : "[FAIL] ") << name << '\n';
		};
		BuildContext context;
		xenolith::font::FontController::Builder fonts("Minimal");
		context.fonts = &fonts;
		context.diagnostic = [&](StringView text) { sprt::cerr << text << '\n'; };
		const auto &project = examples::minimal();
		auto home = project.build("home", context);
		check(bool(home), "generated home builds");
		if (!home) {
			return 1;
		}
		auto form = project.build("form", context);
		check(bool(form), "generated form builds");
		auto input = form ? form->findBinding<TextInput>("deviceName") : nullptr;
		check(input && input->getText() == "Demo & Test", "real bound TextInput initial value");
		check(input && input->getInputHints().layout == TextInputLayout::Text,
				"keyboard hints use native API");
		auto button = home->find<Button>("open-form");
		check(button && button->getString() == "Open the form", "one native button caption");
		check(button && button->getType() == "button", "canonical widget type retained");
		auto source = button ? button->getComponent<SourceElement>() : nullptr;
		check(source && source->identity.type == "a", "HTML tag is separate");
		home->apply(Size2(1'024, 600));
		if (button) {
			auto style = StyleResolver::resolveStyleForNode(button);
			check(style.valid() && style.height().value == 44.0f, "source class selector applies");
			auto internal = StyleResolver::resolveStyleForNode(button->getLabel());
			check(!internal.has(document::ParameterName::CssHeight),
					"internal label excluded from source box rules");
		}
		auto title = home->find<basic2d::Label>("title");
		auto titleStyle = StyleResolver::resolveStyleForNode(title);
		check(titleStyle.color() == Color3B::WHITE, "inherited variable text color");
		bool white = false;
		for (auto &range : title->getStyles()) {
			for (auto &param : range.style.params) {
				if (param.name == basic2d::Label::Style::Name::Color
						&& param.value.color == Color3B::WHITE) {
					white = true;
				}
			}
		}
		check(white, "inherited variable reaches the text run");
		auto actions = home->find<Panel>("actions");
		check(actions && actions->getPathColor().a == 0, "unpainted source panel is transparent");
		auto rail = home->find("system-rail");
		check(rail && rail->getContentSize().width == 64.0f, "rail width is 64");
		check(home->getEvents().size() == 4, "navigation descriptors preserved");
		auto ref = home->ref("open-form");
		check(home->find(ref) == button && form->find(ref) == nullptr,
				"element refs carry instance generation");
		if (input) {
			input->setText("changed draft");
			check(input->getText() == "changed draft", "field remains editable");
			input->setMaxCharsLimit(0);
			input->setText("blocked");
			check(input->getText().empty(), "maxlength zero means zero");
		}
		check(!home->find("review-note"), "review annotations excluded");
		sprt::cout << checks << " checks, " << failures << " failures\n";
		return failures ? 1 : 0;
	});
}
