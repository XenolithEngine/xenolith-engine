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
#include "controls.gen.h"
#include "XLUiScrollSystem.h"
#include "XLInteractiveComponent.h"
#include "XLUiSubWindow.h"

using namespace stappler;
using namespace stappler::xenolith;
using namespace stappler::xenolith::ui;
using namespace stappler::xenolith::ui::generated;

class PopupMemoFixture : public PopupDismissMemo {
public:
	void seed(Time at) { _at = at; }
};

static void checkPopupDismissal(const Callback<void(bool, StringView)> &check) {
	PopupMemoFixture memo;
	const auto closed = Time::microseconds(1'000'000);
	check(!memo.consume(closed), "empty popup dismissal memo accepts a press");
	memo.seed(closed);
	check(!memo.consume(closed + TimeInterval::microseconds(1)),
			"a fresh press after popup close is not its dismissal contact");
	memo.seed(closed);
	check(memo.consume(closed - TimeInterval::microseconds(1)),
			"a press spanning popup close is consumed");
	check(!memo.consume(closed), "popup dismissal memo answers only once");
	memo.seed(closed);
	check(memo.consume(closed), "a press at popup close is consumed");
	memo.seed(closed);
	check(!memo.consume(closed - TapIntervalAllowed),
			"a press outside the tap interval is not a dismissal contact");
	memo.seed(closed);
	memo.clear();
	check(!memo.consume(closed), "clearing popup dismissal permits a press");
}

class ScrollFixture : public ScrollSystem {
public:
	using ScrollSystem::handleSwipeGesture;
	uint64_t flingTime() const { return _flingTime; }
	void prepare() { _range = Size2(2000, 2000); setIndicatorMode(IndicatorMode::Never); }
	void begin(const InputEvent &event) {
		for (auto &recognizer : _recognizers) { recognizer->handleInputEvent(event, 1); }
	}
};

class SwipeFixture : public GestureSwipeRecognizer {
public:
	void seedVelocity(uint64_t age) {
		_swipeBegin = true;
		_gesture.velocity = Vec2(0, 400);
		_lastTime = Time::microseconds(Time::now().toMicros() - age);
	}
};

static void checkScrollContinuity(const Callback<void(bool, StringView)> &check) {
	auto node = Rc<Node>::create();
	auto scroll = node->addSystem(Rc<ScrollFixture>::create(
			document::Overflow::Auto, document::Overflow::Auto));
	scroll->prepare();
	InputEvent event;
	event.data = InputEventData{77, InputEventName::Begin};
	event.data.input.button = InputMouseButton::MouseLeft;
	event.data.input.modifiers = InputModifier::Touch;
	event.currentTime = 1'000'000;
	GestureSwipe swipe;
	swipe.input = &event;
	swipe.event = GestureEvent::Ended;
	swipe.velocity = Vec2(0, 400);
	auto frame = [&](uint64_t clock, float dt) {
		UpdateTime time;
		time.global = clock;
		time.dt = dt;
		scroll->update(time);
	};
	scroll->setScrollPosition(Vec2(100, 100));
	scroll->handleSwipeGesture(swipe);
	auto releaseTime = scroll->flingTime();
	frame(releaseTime - 10'000, .1f);
	frame(releaseTime, .1f);
	check(scroll->getScrollPosition() == Vec2(100, 100),
			"release does not consume the time before it in the same frame");
	frame(releaseTime + 100'000, .1f);
	const auto oneStep = scroll->getScrollPosition();
	scroll->setScrollPosition(Vec2(100, 100));
	scroll->handleSwipeGesture(swipe);
	releaseTime = scroll->flingTime();
	for (uint64_t i = 1; i <= 10; ++i) { frame(releaseTime + i * 10'000, .01f); }
	check(scroll->getScrollPosition().distance(oneStep) < .001f,
			"fling distance is independent of frame subdivision");
	const auto held = scroll->getScrollPosition();
	scroll->begin(event);
	frame(releaseTime + 200'000, .1f);
	check(scroll->getScrollPosition() == held,
			"contact stops coasting before the swipe threshold without moving the offset");
	scroll->handleSwipeGesture(swipe);
	scroll->setScrollPosition(Vec2(120, 120));
	frame(releaseTime + 300'000, .1f);
	check(scroll->getScrollPosition() == Vec2(120, 120),
			"explicit reveal cancels coasting at its current destination");
	Vec2 released;
	auto recognizer = Rc<SwipeFixture>::create([&](const GestureSwipe &s) {
		if (s.event == GestureEvent::Ended) { released = s.velocity; }
		return true;
	}, InputSwipeInfo());
	recognizer->handleInputEvent(event, 1);
	recognizer->seedVelocity(300'000);
	event.data.event = InputEventName::End;
	recognizer->handleInputEvent(event, 1);
	check(released == Vec2::ZERO, "stationary hold discards stale release velocity");
	event.data.event = InputEventName::Begin;
	recognizer->handleInputEvent(event, 1);
	recognizer->seedVelocity(0);
	event.data.event = InputEventName::End;
	recognizer->handleInputEvent(event, 1);
	check(released.y == 400, "fresh movement keeps touch inertia");
}

static void checkVariableCache(const Callback<void(bool, StringView)> &check) {
	auto makeNode = [](Node *parent, StringView name) {
		auto node = Rc<Node>::create();
		if (parent) { parent->addChild(node); }
		SourceElement source;
		source.identity.type = "div";
		source.identity.name = name.str<Interface>();
		source.parent = parent;
		source.scope = parent ? parent->getComponent<SourceElement>()->scope : node.get();
		node->setComponent<SourceElement>(sp::move(source));
		if (parent) {
			parent->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> source) {
				source->children.emplace_back(node);
				return true;
			});
		}
		return node;
	};
	auto root = makeNode(nullptr, "root");
	auto branch = makeNode(root, "branch");
	auto leaf = makeNode(branch, "leaf");
	auto sibling = makeNode(branch, "sibling");
	auto styles = root->addSystem(Rc<StyleSystem>::create());
	styles->addStyle(
			":root {--tone:red;--derived:var(--tone);--label:hello; color:var(--derived)}"
			"#branch {--tone:blue} #leaf,#sibling {color:var(--derived)}");
	StyleResolver::dropMatchCache();
	auto before = getVisitAccount();
	auto cold = StyleResolver::resolveStyleForNode(leaf);
	auto after = getVisitAccount();
	check(cold.color() == Color3B(255, 0, 0)
			&& cold.getCustomProperty("--tone") == "blue",
			"source cache keeps variables computed at their declaring element");
	check(after.styleVariableLevels - before.styleVariableLevels == 2,
			"only levels declaring variables compute an environment");
	before = after;
	auto warm = StyleResolver::resolveStyleForNode(leaf);
	auto warmAccount = getVisitAccount();
	check(warmAccount.stylePendingParses == before.stylePendingParses
			&& warmAccount.stylePendingCacheHits > before.stylePendingCacheHits,
			"warm source parameters replay without expanding or parsing declarations");
	auto shared = StyleResolver::resolveStyleForNode(sibling);
	after = getVisitAccount();
	check(warm.color() == cold.color() && shared.color() == cold.color()
			&& warm.getCustomPropertiesHash() == cold.getCustomPropertiesHash(),
			"warm and sibling resolves retain cold values and digest");
	check(after.styleVariableExpansions == before.styleVariableExpansions
			&& after.styleVariableLevels == before.styleVariableLevels
			&& after.styleVariableHits > before.styleVariableHits,
			"unchanged ancestors and declaration-free siblings do not expand variables");
	setStyleVariable(root, "--tone", "green");
	auto changed = StyleResolver::resolveStyleForNode(leaf);
	check(changed.color() == Color3B(0, 128, 0)
			&& changed.getCustomPropertiesHash() != cold.getCustomPropertiesHash(),
			"ancestor variable change invalidates descendant environments");
	removeStyleVariable(root, "--tone");
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(255, 0, 0),
			"removing a local override restores stylesheet variables");
	branch->setOrUpdateComponent<SourceElement>([](NotNull<SourceElement> source) {
		source->inlineStyle = "--derived:purple";
		return true;
	});
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(128, 0, 128),
			"inline variable changes invalidate warm descendants");
	branch->setOrUpdateComponent<SourceElement>([](NotNull<SourceElement> source) {
		source->inlineStyle.clear();
		return true;
	});
	styles->addStyle("#branch {--a:var(--b);--b:var(--a)}"
			"#leaf {color:var(--a,orange);width:var(--absent,37px)}"
			"@media (x-option: accent) { :root {--tone:purple} }");
	auto fallback = StyleResolver::resolveStyleForNode(leaf);
	check(fallback.color() == Color3B(255, 165, 0) && fallback.width().value == 37.0f,
			"cached invalid cycles and missing variables preserve fallbacks");
	styles->addStyle("#leaf {color:var(--derived)}");
	styles->setMediaOption("accent", true);

	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(128, 0, 128),
			"media changes invalidate computed custom properties");
	styles->setMediaOption("accent", false);
	branch->setOrUpdateComponent<SourceElement>([](NotNull<SourceElement> source) {
		source->identity.classes.emplace("active");
		return true;
	});
	styles->addStyle(".active {--derived:yellow}");
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(255, 255, 0),
			"identity changes select new variable declarations");
	for (auto node : {branch, leaf, sibling}) {
		node->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> source) {
			source->scope = branch;
			return true;
		});
	}
	auto nested = branch->addSystem(Rc<StyleSystem>::create());
	nested->setStyleSheet(Rc<StyleSheet>::create(":root {--derived:blue} #leaf {color:var(--derived)}"));
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(0, 0, 255),
			"nested source scope has a distinct variable context");
	branch->removeSystem(nested);
	for (auto node : {branch, leaf, sibling}) {
		node->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> source) {
			source->scope = root;
			return true;
		});
	}
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(255, 255, 0),
			"removing a nested stylesheet restores outer declarations");
	styles->addStyle("#branch:hover {--derived:blue}"
			"#branch > div:last-child {--derived:orange}");
	branch->setOrUpdateComponent<SourceElement>([](NotNull<SourceElement> source) {
		source->state = [] { return toInt(InteractiveState::Hover); };
		return true;
	});
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(0, 0, 255),
			"interactive state invalidates inherited declarations");
	branch->setOrUpdateComponent<SourceElement>([](NotNull<SourceElement> source) {
		source->state = nullptr;
		source->children.pop_back();
		return true;
	});
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(255, 165, 0),
			"logical sibling changes invalidate structural variable rules");
	branch->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> source) {
		source->children.emplace_back(sibling);
		return true;
	});
	auto alternate = makeNode(root, "alternate");
	setStyleVariable(alternate, "--derived", "blue");
	leaf->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> source) {
		source->parent = alternate;
		return true;
	});
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(0, 0, 255),
			"logical reparenting invalidates inherited variables");
	auto reparented = StyleResolver::resolveStyleForNode(leaf);
	StyleResolver::dropMatchCache();
	auto uncached = StyleResolver::resolveStyleForNode(leaf);
	check(reparented.color() == uncached.color()
			&& reparented.getCustomPropertiesHash() == uncached.getCustomPropertiesHash(),
			"warm reparented style equals cold resolution");
	styles->setStyleSheet(Rc<StyleSheet>::create(":root {--derived:purple}"
			"#leaf {color:var(--derived)}"));
	leaf->setOrUpdateComponent<SourceElement>([&](NotNull<SourceElement> source) {
		source->parent = root;
		return true;
	});
	check(StyleResolver::resolveStyleForNode(leaf).color() == Color3B(128, 0, 128),
			"stylesheet replacement invalidates warm environments");
	StyleResolver::dropMatchCache();
	leaf->removeFromParent();
	sibling->removeFromParent();
	branch->removeFromParent();
	alternate->removeFromParent();
	root = nullptr;
	check(cold.getCustomProperty("--label") == "hello"
			&& cold.getCustomProperty("--derived") == "red",
			"resolved variable text survives cache reset and stylesheet destruction");
	for (size_t i = 0; i < 32; ++i) {
		auto nextRoot = makeNode(nullptr, "root");
		auto nextLeaf = makeNode(nextRoot, "leaf");
		auto nextStyles = nextRoot->addSystem(Rc<StyleSystem>::create());
		nextStyles->setStyleSheet(Rc<StyleSheet>::create(
				":root {--tone:blue} #leaf {color:var(--tone)}"));
		check(StyleResolver::resolveStyleForNode(nextLeaf).color() == Color3B(0, 0, 255),
				"new trees cannot reuse disposed variable environments");
	}
	auto legacyRoot = Rc<Node>::create();
	auto legacyLeaf = legacyRoot->addChild(Rc<Node>::create());
	legacyLeaf->setName("leaf");
	auto legacyStyles = legacyRoot->addSystem(Rc<StyleSystem>::create());
	legacyStyles->setStyleSheet(Rc<StyleSheet>::create(
			":root {--tone:red;--derived:var(--tone)}"
			"#leaf {--tone:blue;color:var(--derived)}"));
	check(StyleResolver::resolveStyleForNode(legacyLeaf).color() == Color3B(0, 0, 255),
			"legacy scopes retain substitution against the final variable table");
	StyleResolver::dropMatchCache();
}

static void checkPendingCache(const Callback<void(bool, StringView)> &check) {
	auto makeNode = [](Node *parent, StringView name) {
		auto node = Rc<Node>::create();
		if (parent) {
			parent->addChild(node);
		}
		SourceElement source;
		source.identity.type = "div";
		source.identity.name = name.str<Interface>();
		source.parent = parent;
		source.scope = parent ? parent->getComponent<SourceElement>()->scope : node.get();
		node->setComponent<SourceElement>(sp::move(source));
		return node;
	};
	auto root = makeNode(nullptr, "root");
	auto branch = makeNode(root, "branch");
	auto leaf = makeNode(branch, "leaf");
	auto styles = root->addSystem(Rc<StyleSystem>::create());
	styles->addStyle(":root {--tone:red;--size:31px;--alpha:.4;--edge:3px solid var(--tone);"
			"--family:CacheOne;--image:url(one.png);--columns:1fr 2fr;--invalid:not-a-size}"
			"#branch {color:var(--tone);width:var(--size);opacity:var(--alpha);"
			"font-family:var(--family);border:var(--edge)}"
			"#leaf {color:blue;border:var(--edge);width:var(--missing,17px);"
			"height:var(--invalid);min-width:var(--unknown);background-image:var(--image);"
			"grid-template-columns:var(--columns)} #leaf {border-top-width:1px}"
			"@media (x-option:wide) {#leaf {width:var(--size)}}");
	StyleResolver::dropMatchCache();
	auto cold = StyleResolver::resolveStyleForNode(leaf);
	auto before = getVisitAccount();
	auto warm = StyleResolver::resolveStyleForNode(leaf);
	auto after = getVisitAccount();
	check(warm.color() == Color3B(0, 0, 255) && warm.width().value == 17 && warm.opacity() == 255,
			"cached ancestors preserve own cascade, non-inherited sizes and opacity");
	document::StyleValue border;
	check(warm.getValue(document::ParameterName::CssBorderTopWidth, border)
					&& border.sizeValue.value == 1
					&& warm.getValue(document::ParameterName::CssBorderRightWidth, border)
					&& border.sizeValue.value == 3,
			"cached shorthand preserves later longhand overrides and its other sides");
	check(after.stylePendingCacheHits > before.stylePendingCacheHits
					&& after.stylePendingParses - before.stylePendingParses == 3
					&& after.stylePendingStringDeclarations - before.stylePendingStringDeclarations
							== 3,
			"warm pending cache parses only declarations that intern result-local strings");
	check(warm.fontFamily() == "CacheOne"
					&& warm.getString(document::ParameterName::CssBackgroundImage) == "one.png"
					&& warm.gridTemplateColumns() == "1fr 2fr",
			"string declarations keep independent font, image and grid IDs in each result");
	auto parent = StyleResolver::resolveStyleForNode(branch);
	check(parent.width().value == 31 && parent.opacity() == 102
					&& parent.color() == Color3B(255, 0, 0),
			"a rule first cached for inheritance retains all of its own parameters");
	check(warm.height().isAuto() && warm.minWidth().isAuto(),
			"invalid and unresolved pending declarations remain absent on cache hits");
	setStyleVariable(root, "--invalid", "41px");
	setStyleVariable(root, "--unknown", "23px");
	auto changed = StyleResolver::resolveStyleForNode(leaf);
	check(changed.height().value == 41 && changed.minWidth().value == 23,
			"environment changes invalidate cached parse failures and unresolved declarations");
	styles->setMediaOption("wide", true);
	check(StyleResolver::resolveStyleForNode(leaf).width().value == 31,
			"media activation invalidates pending cache with unchanged declaration text");
	styles->setMediaOption("wide", false);
	check(StyleResolver::resolveStyleForNode(leaf).width().value == 17,
			"media deactivation removes cached parameters");
	setStyleVariable(root, "--family", "CacheTwo");
	setStyleVariable(root, "--image", "url(two.png)");
	setStyleVariable(root, "--columns", "2fr 3fr");
	auto strings = StyleResolver::resolveStyleForNode(leaf);
	check(strings.fontFamily() == "CacheTwo"
					&& strings.getString(document::ParameterName::CssBackgroundImage) == "two.png"
					&& strings.gridTemplateColumns() == "2fr 3fr"
					&& warm.fontFamily() == "CacheOne",
			"changing string variables preserves previously returned overlays");
	StyleResolver::dropMatchCache();
	leaf->removeFromParent();
	branch->removeFromParent();
	root = nullptr;
	check(strings.fontFamily() == "CacheTwo" && warm.fontFamily() == "CacheOne"
					&& cold.getString(document::ParameterName::CssBackgroundImage) == "one.png",
			"result-local strings survive pending-cache and stylesheet destruction");
}

int main(int argc, const char *argv[]) {
	return perform_main(argc, argv, [&] {
		int checks = 0, failures = 0;
		auto check = [&](bool value, StringView name) {
			++checks;
			failures += !value;
			sprt::cout << (value ? "[ OK ] " : "[FAIL] ") << name << '\n';
		};
		checkVariableCache(check);
		checkPopupDismissal(check);
		checkPendingCache(check);
		checkScrollContinuity(check);
		BuildContext context;
		xenolith::font::FontController::Builder fonts("Fixture");
		context.fonts = &fonts;
		FactoryRegistry factories;
		context.factories = &factories;
		context.diagnostic = [](StringView) { };
		const auto &project = examples::controls();
		check(!project.build("controls", context), "missing extension refuses construction");
		factories.emplace("extension", [] { return Rc<Panel>::create(); });
		auto view = project.build("controls", context);
		check(bool(view), "all supported controls compile and build");
		if (!view) {
			return 1;
		}
		view->apply(Size2(1'024, 600));
		auto field = view->find<TextInput>("field");
		check(field && field->getComponent<InteractiveComponent>()
						&& hasFlag(field->getComponent<InteractiveComponent>()->state,
								InteractiveState::Required),
				"required uses native state");
		check(field && field->getText() == "-", "numeric draft preserved");
		check(field && field->getInputHints().flags == TextInputHintFlags::Signed,
				"native input flags");
		auto secret = view->find<TextInput>("secret");
		check(secret && secret->getPasswordMode() == TextInputPasswordMode::ShowNone,
				"password policy belongs to native input");
		auto multiline = view->find<TextView>("multiline");
		check(multiline && multiline->getText() == "Line 1\nLine 2", "real multiline control");
		if (multiline) {
			multiline->setMaxCharsLimit(12);
			multiline->setText("1234567890123");
		}
		check(multiline && multiline->getText() == "123456789012", "multiline maxlength");
		auto checkbox = view->find<Checkbox>("check");
		check(checkbox && checkbox->isChecked(), "real checked checkbox");
		auto choice = view->find<Select>("choice");
		check(choice && choice->getValue() == "second", "real selected option");
		auto number = view->find<NumberField>("number");
		check(number && number->getValue() == 5.0 && number->getStep() == 0.5
						&& !number->isLiveCommit(),
				"typed numeric commit contract");
		auto rich = view->find<basic2d::Label>("rich");
		check(rich && rich->getString8() == "One bold em done\nline", "rich text is one run");
		check(rich && rich->getStyles().size() >= 4, "styled inline ranges retained");
		auto em = view->find("em");
		auto style = em ? StyleResolver::resolveStyleForNode(em) : ResolvedStyle();
		check(style && style.color().r == 252 && style.fontWeight().get() == 700,
				"inline style and inheritance");
		auto half = view->find("half");
		check(half && half->getContentSize().width == 180.0f,
				"percentage uses parent's content box");
		auto first = view->find("first"), second = view->find("second");
		check(first && second && first->getLocalZOrder() > second->getLocalZOrder(),
				"explicit paint order");
		check(first->getLocalZOrder() > view->find("custom")->getLocalZOrder(),
				"positive paint order outranks default siblings");
		auto source = first->getComponent<SourceElement>();
		check(source && source->parent == view->getRoot(),
				"paint reorder preserves logical ancestry");
		auto scroll = view->find("scroller");
		check(scroll && scroll->getSystemByType<ScrollSystem>(), "scroll uses native system");
		check(view->find("scroll-text")->getContentSize().height == 200.0f,
				"explicit label height survives flex measurement");
		check(view->find("grid-fixed")->getContentSize() == Size2(40, 30),
				"fixed source grid box overrides stretch");
		check(view->find("grid-bounded")->getContentSize() == Size2(60, 40),
				"source grid max box respects end alignment");
		check(view->find<basic2d::VectorSprite>("image"), "SVG uses native image");
		if (field) {
			field->setMaxCharsLimit(2);
			field->setText("A😀");
			check(field->getText() == "A", "UTF-16 bound does not split surrogate pair");
		}
		auto styles = view->getDocument()->getSystemByType<StyleSystem>();
		styles->addStyle("html:root > body:nth-child(2) > main > #first:nth-of-type(3) { opacity: .6; }"
      "#first + #second { opacity: .7; } #rich:empty { color: red; }"
      "#rich { opacity: .5; } #bold { opacity: .5; } #em { opacity: .5; }"
				"#first:nth-of-type(3) {color:red;} #first:not(.never) {color:blue;}"
				"#first:nth-of-type(3) {font-weight:500;}");
		view->apply(Size2(1'024, 600));
		view->getRoot()->sortAllChildren();
		auto firstStyle = StyleResolver::resolveStyleForNode(first);
		auto secondStyle = StyleResolver::resolveStyleForNode(second);
		check(firstStyle.opacity() == uint8_t(0.6f * 255.0f),
				"root, head slot and source of-type selectors");
		check(firstStyle.color() == Color3B(0, 0, 255),
				"repeated structured rules retain cascade order");
		check(secondStyle.opacity() == uint8_t(0.7f * 255.0f),
				"adjacent source sibling after paint sort");
		auto richStyle = StyleResolver::resolveStyleForNode(rich);
		check(richStyle.color() == Color3B::WHITE, "normalized text prevents empty match");
		check(styles->getStyleSheet()->isSourceScope(), "stylesheet rebuild preserves source mode");
		check(rich->getOpacity() < .51f && rich->getOpacity() > .49f,
				"text owner opacity applied once");
		const auto &ranges = rich->getStyles();
		bool nestedOpacity = false;
		for (auto &range : ranges) {
			for (auto &parameter : range.style.params) {
				if (parameter.name == basic2d::Label::Style::Name::Opacity
						&& parameter.value.opacity == 31) {
					nestedOpacity = true;
				}
			}
		}
		check(nestedOpacity, "nested inline and owner opacity reach the absolute text range");
		auto plain = view->find("plain");
		check(StyleResolver::resolveStyleForNode(plain).opacity() == 255,
				"opacity is not inherited in source mode");
		styles->addStyle(
				"#rich {--tone:red;--derived:var(--tone);color:var(--derived)} #plain "
				"{--tone:blue}");
		view->apply(Size2(1'024, 600));
		check(StyleResolver::resolveStyleForNode(plain).color() == Color3B(255, 0, 0),
				"inherited color uses the declaring element variables");
		styles->addStyle("#plain {color:var(--derived)}");
		view->apply(Size2(1'024, 600));
		check(StyleResolver::resolveStyleForNode(plain).color() == Color3B(255, 0, 0),
				"inherited custom property keeps its computed value");
		if (choice) {
			choice->setValue("first", true);
			view->apply(Size2(1'024, 600));
			auto option = StyleResolver::resolveStyleForNode(view->find("option-first"));
			check(option.color().r == 255 && choice->getLabel()->getStyles().size() == 1,
					"selection change applies option style to real label");
			auto option2 = StyleResolver::resolveStyleForNode(view->find("option-second"));
			check(option2.color() == Color3B::WHITE, "option checked state follows native value");
		}
		check(view->find<basic2d::Sprite>("raster"), "raster uses native sprite");
		bool composed = false;
		for (auto &range : view->find<basic2d::Label>("opacity-text")->getStyles()) {
			for (auto &parameter : range.style.params) {
				if (parameter.name == basic2d::Label::Style::Name::Opacity
						&& parameter.value.opacity == 63) {
					composed = true;
				}
			}
		}
		check(composed, "physical ancestors and text opacity compose once");
		auto retainedRoot = Rc<Node>(view->getDocument());
		auto ref = view->ref("field");
		view = nullptr;
		check(!retainedRoot->getComponent<SourceElement>(),
				"retained widget tree loses disposed source pointers");
		auto next = project.build("controls", context);
		check(next && !next->find(ref), "disposed instance reference rejected");
		sprt::cout << checks << " checks, " << failures << " failures\n";
		return failures ? 1 : 0;
	});
}
