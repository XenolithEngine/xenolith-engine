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

#include "XLCommon.h"

#include "XLContext.h"
#include "XL2dSceneContent.h"
#include "XLRemoteWindow.h"
#include "XLUiButton.h"
#include "XLDirector.h"
#include "XLAppWindow.h"
#include "XLInputListener.h" // DEBUG: verify forwarded input reaches the scene
#include "XLUiCloseGuardWidget.h"
#include "XLEntryPoint.h"
#include "XLClientContext.h"
#include "XLSceneInspector.h"
#include "XLUiTextInput.h"
#include "XLUiTextView.h"
#include "XLTextInputManager.h"
#include "XLUiStyleResolver.h"
#include "XLUiSelect.h"
#include "XLUiSubWindow.h"
#include "XLUiSubWindowSession.h"

#include <stdlib.h> // getenv for the screenshot output path

#include "ClientScene.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::client {

bool ClientScene::init(NotNull<AppThread> app, NotNull<core::RenderServerChannel> window,
		const core::FrameConstraints &constraints) {
	// Используем примитивы из пакета ui
	// Это также подключает и примитивы из basic2d, поверх которого реализован ui
	using namespace ui;

	// Инициализируем суперкласс
	if (!Scene2d::init(app, window, constraints)) {
		return false;
	}

	// Создаём объект, хранящий содержимое сцены
	// Содержимое сцены связывается с конкретным проходом очереди рендеринга
	// Для нескольких проходов в рамках одной сцены потребуется несколько таких объектов
	auto content = Rc<SceneContent2d>::create();

	// Задаём параметры освещения по умолчанию, чтобы эффекты теней работали
	// Модуль ui этого не делает, поскольку не использует тени
	content->setDefaultLights();

	// Простой закрашенный квадрат (узел Layer на базе SolidImage). Шрифты пока недоступны,
	// поэтому рисуем только сплошной прямоугольник — минимальная проверка клиентского рендеринга.
	_square = content->addChild(Rc<basic2d::Layer>::create(Color4F(0.2f, 0.6f, 1.0f, 1.0f)));
	_square->setContentSize(Size2(256.0f, 256.0f));
	_square->setAnchorPoint(Anchor::Middle);

	// Текстовая метка — рендеринг шрифта на удалённом клиенте. Материал атласа шрифта компилируется на
	// сервере (RemoteWindow::compileMaterials -> WindowCode::CompileMaterials), глифы растеризуются там же.
	_label = content->addChild(Rc<basic2d::Label>::create("REMOTE"));
	_label->setFontSize(96);
	_label->setAnchorPoint(Anchor::Middle);
	_label->setColor(Color4F::BLACK);
	// The headless client has no deferred-vertex work queue (the default path errors with "BusDelegate not
	// attached"); generate the label quads in the foreground instead.
	_label->setDeferred(false);

	/* Текстовое поле — единственная проверка текстового ввода, которую нельзя подделать.
	
	Оно не декорация: `TextInput::focus()` уходит в `TextInputManager::run` -> 
	`getRenderServer()->acquireTextInput(...)`, то есть на `RemoteWindow`. Без сфокусированного поля
	запрос ввода вообще не покидает клиента, и проверка «эхо доходит» проверяла бы пустоту.
	
	Резолвер стилей нужен полю, а не сцене: без него у поля нет ни шрифта, ни цвета каретки. */
	content->addSystem(Rc<ui::StyleResolver>::create(true));

	_input = content->addChild(Rc<ui::TextInput>::create(), ZOrder(1));
	_input->setName("remote-input");
	_input->setPlaceholder("remote text");
	// Мигающая каретка — подбрасывание монеты в неподвижном снимке.
	_input->setCaretBlink(false);
	_input->setContentSize(Size2(320.0f, 48.0f));

	if (::getenv("XL_CLIENT_SECOND_FIELD")) {
		_secondInput = content->addChild(Rc<ui::TextInput>::create(), ZOrder(1));
		_secondInput->setName("remote-second-input");
		_secondInput->setCaretBlink(false);
		_secondInput->setContentSize(Size2(320.0f, 48.0f));
		_secondInput->setPosition(Vec2(48.0f, 48.0f));
		_input->setNavigateCallback([this](bool) {
			_secondInput->focus();
			return true;
		});
		_secondInput->setNavigateCallback([this](bool) {
			_input->focus();
			return true;
		});
		_input->setEnterCallback([this] { ++_accepts[0]; });
		_secondInput->setEnterCallback([this] { ++_accepts[1]; });
	}

	_select = content->addChild(Rc<ui::Select>::create(), ZOrder(2));
	_select->setName("remote-select");
	const StringView options[] = {"first", "second", "third"};
	_select->setOptions(ui::makeSelectOptions(SpanView<StringView>(options)));
	_select->setContentSize(Size2(240.0f, 40.0f));

	// Применяем содержимое сцены
	setContent(content);

	// Команды инспектора регистрируются на SceneContent, поэтому — после setContent
	registerCommands();
	registerTextCommand();
	registerInputCommand();

	// Remote runtime font materials are now forwarded to the server for compilation; enable text.
	// XL_HIDE_FPS=1 hides the counter, as in testapp: it changes every frame, so a scene showing it
	// never settles into two identical frames.
	bool fpsVisible = true;
	if (auto value = ::getenv("XL_HIDE_FPS")) {
		fpsVisible = StringView(value) == "0";
	}
	setFpsVisible(fpsVisible);

	// What reaches the scene graph, for `client-input`: presses and moves, hover, scroll and two keys
	// nothing binds (printable keys become text in the focused field, arrows are hotkeys).
	auto listener = content->addSystem(Rc<InputListener>::create());
	_inputListener = listener;
	listener->addTouchRecognizer([this](const GestureData &data) -> bool {
		recordInput("touch", *data.input);
		return true;
	});
	listener->addMoveRecognizer([this](const GestureData &data) -> bool {
		recordInput("move", *data.input);
		return true;
	});
	listener->addScrollRecognizer([this](const GestureScroll &data) -> bool {
		recordInput("scroll", *data.input);
		return true;
	});
	listener->addKeyRecognizer([this](const GestureData &data) -> bool {
		recordInput("key", *data.input);
		return true;
	}, InputKeyInfo(makeKeyMask({InputKeyCode::F5, InputKeyCode::F6})));

	// DEBUG (reverse direction): a static region that requests a custom OS cursor. The scene graph
	// computes this as a WindowLayer; the headless client forwards it to the server (WindowCode::
	// UpdateLayers), which applies it to the real OS window. A fixed 200x120 region at (50, 600) so the
	// forwarded layer's rect + cursor can be verified in the server log.
	auto cursorRegion =
			content->addChild(Rc<basic2d::Layer>::create(Color4F(1.0f, 1.0f, 0.0f, 0.35f)));
	cursorRegion->setContentSize(Size2(100.0f, 120.0f));
	cursorRegion->setAnchorPoint(Anchor::BottomLeft);
	cursorRegion->setPosition(Vec2(120.0f, 600.0f));
	auto cursorListener = cursorRegion->addSystem(Rc<InputListener>::create());
	cursorListener->setCursor(WindowCursor::Pointer);

	return true;
}

// Геометрия сцены изменилась, обнвляем содержимое соотвественно
void ClientScene::handleContentSizeDirty() {
	Scene2d::handleContentSizeDirty();

	// Центрируем квадрат при каждом изменении размера сцены
	if (_square) {
		_square->setPosition(_contentSize / 2.0f);
	}
	if (_label) {
		_label->setPosition(_contentSize / 2.0f);
	}
	if (_input) {
		// Top-left, not bottom-left: the FPS overlay lives in the bottom corner and would draw over
		// the field, making a visual check of the text useless.
		_input->setAnchorPoint(Vec2(0.0f, 1.0f));
		_input->setPosition(Vec2(48.0f, _contentSize.height - 48.0f));
	}
	if (_select) {
		_select->setAnchorPoint(Vec2(0.0f, 1.0f));
		_select->setPosition(Vec2(48.0f, _contentSize.height - 112.0f));
	}
}

// The scene an AppNotify { label } is applied to; the handler outlives scenes.
static ClientScene *s_messageScene = nullptr;

void ClientScene::handleEnter(Scene *scene) {
	Scene2d::handleEnter(scene);

	s_messageScene = this;

	// Проверяем, что система действий (runAction) работает в контексте удалённого клиента.
	// Квадрат бесконечно пульсирует масштабом. Пока действие активно,
	// Director::hasActiveInteractions() == true, поэтому после каждого кадра клиент посылает
	// серверу setReadyForNextFrame, а сервер обеспечивает непрерывную выдачу кадров.
	// CallFunc в конце каждого цикла логирует счётчик — так в логе клиента видно, что действие
	// реально продвигается во времени (то есть кадры действительно поступают).
	/* Фокус берётся здесь, а не по команде инспектора: acquireTextInput должен уйти на сервер сам,
	как только сцена поехала, — иначе проверка эха зависела бы от того, что драйвер не забыл его
	попросить. */
	if (_input) {
		_input->focus();
	}

	startAnimation();
}

void ClientScene::startAnimation() {
	if (_square && !_animStarted) {
		_animStarted = true;
		/* 1.1, not more: remote-select lies above the square (ZOrder 2) at y 112..152 from the top, and
		its white background is invisible over the white window. At 800x600 the square reaches it past a
		scale of 1.16, and a larger pulse looked like a corner lost by the renderer. */
		_square->runAction(Rc<RepeatForever>::create(Rc<Sequence>::create(
				Rc<ScaleTo>::create(0.6f, 1.1f), Rc<ScaleTo>::create(0.6f, 1.0f), [this] {
			++_animTick;
			//log::source().info("ClientScene", "animation tick ", _animTick);
		})));
	}
}

void ClientScene::handleExit() {
	if (s_messageScene == this) {
		s_messageScene = nullptr;
	}
	Scene2d::handleExit();
}

void ClientScene::setMessageLabel(StringView str) {
	if (_label) {
		_label->setString(str);
	}
}

void ClientScene::stopAnimation() {
	if (_square && _animStarted) {
		_animStarted = false;
		_square->stopAllActions();
		_square->setScale(1.0f);
	}
}

/* Наблюдаемая точка для драйвера: что клиент ЗНАЕТ о своём окне, отдельно от того, что он
нарисовал.
   
Разделение существенно. Сцена клиента перестраивалась при ресайзе и до M4 — констрейнты едут в
каждом AcquireFrame. Не работало другое: окно на клиенте не знало о себе ничего после announce, а
телеметрию сервер вообще не слал, поэтому FPS-панель показывала 1.0/1.0/0.0 — заглушечные значения,
неотличимые снаружи от «сервер медленный». Поэтому команда отдаёт и размер сцены, и зеркала окна: без
такого разделения проверка ресайза проходила бы, ничего не проверяя. */
static Vector<Value> s_appMessageLog;

void installAppMessageLog(ClientContext *ctx) {
	ctx->setAppMessageHandler([](Value &&val, Rc<AppReply> &&reply) {
		if (!reply && s_messageScene && val.isString("label")) {
			s_messageScene->setMessageLabel(val.getString("label"));
		}
		if (s_appMessageLog.size() >= 32) {
			s_appMessageLog.erase(s_appMessageLog.begin());
		}
		Value entry;
		entry.setBool(reply != nullptr, "request");
		entry.setValue(val, "value");
		s_appMessageLog.emplace_back(sp::move(entry));
		if (reply) {
			Value answer;
			answer.setValue(sp::move(val), "clientEcho");
			reply->send(answer);
		}
	});
}

const Vector<Value> &getAppMessageLog() { return s_appMessageLog; }

void ClientScene::registerCommands() {
	auto content = getContent();

	/* Ask the server's application something: { value, timeout } -> { ok, status, reply }.
	`timeout` is in milliseconds; an unanswered request completes with a timeout and keeps the
	session. */
	inspector::addCommand(content, "client-app-request",
			"Send the server an application request: { value, timeout (ms) }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		auto thread =
				_director ? dynamic_cast<ClientAppThread *>(_director->getApplication()) : nullptr;
		if (!thread) {
			Value result;
			result.setBool(false, "ok");
			result.setString("not a remote client", "error");
			done(sp::move(result));
			return;
		}
		auto timeout = uint64_t(req.getInteger("timeout", 5'000)) * 1'000;
		if (!thread->sendAppRequest(req.getValue("value"),
					[done](Status st, Value &&reply) mutable {
			Value result;
			result.setBool(st == Status::Ok, "ok");
			result.setString(sprt::status::getStatusName(st), "status");
			result.setValue(sp::move(reply), "reply");
			done(sp::move(result));
		}, timeout)) {
			Value result;
			result.setBool(false, "ok");
			result.setString("the server takes no application messages", "error");
			done(sp::move(result));
		}
	});

	/* Popups on a client: { op: open | close | tip | state }. A client opens no windows of its own,
	so the drop-down's list and a hint are in-scene overlays; `state` says whether each is up and
	whether the list became a native window (it must not). */
	/* The square's animation: { op: stop | start }. It is what keeps the client drawing; stopped,
	two frames of the idle scene are the same frame, which is what comparing a partial redraw with a
	full one needs. */
	inspector::addCommand(content, "client-animation", "Stop or start the square: { op }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		if (req.getString("op") == "stop") {
			stopAnimation();
		} else {
			startAnimation();
		}
		Value result;
		result.setBool(true, "ok");
		result.setBool(_animStarted, "running");
		done(sp::move(result));
	});

	inspector::addCommand(content, "client-popup",
			"Drive the drop-down and a hint: { op: open|close|tip|state } -> { open, native, tip }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		auto op = req.getString("op");
		auto window = _director ? _director->getRenderServer() : nullptr;
		auto session = window ? ui::SubWindowSession::get(window) : nullptr;
		Value result;
		if (op == "open" && _select) {
			result.setBool(_select->open(), "opened");
		} else if (op == "close" && _select) {
			_select->close();
		} else if (op == "tip" && session) {
			session->showTip("remote hint", Vec2(48.0f, _contentSize.height - 160.0f),
					_contentSize.height);
		}
		auto popup = _select ? _select->getPopup() : nullptr;
		result.setBool(true, "ok");
		result.setBool(popup != nullptr, "open");
		result.setBool(popup && popup->isNative(), "native");
		result.setBool(session && session->hasTip(), "tip");
		done(sp::move(result));
	});

	// Send the server's application a notification: { value }.
	inspector::addCommand(content, "client-app-notify",
			"Send the server an application notification: { value }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		auto thread =
				_director ? dynamic_cast<ClientAppThread *>(_director->getApplication()) : nullptr;
		Value result;
		result.setBool(thread && thread->sendAppNotification(req.getValue("value")), "ok");
		done(sp::move(result));
	});

	/* Ask the server for another window: { id, width, height }.

	The first window a client has is asked for at startup (XL_CLIENT_CREATE_WINDOW) because an
	inspector needs a window to exist at all; this is the same request, driven from outside. */
	inspector::addCommand(content, "client-create-window",
			"Ask the server for a window: { id, width, height }; answers { ok, status, id }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		auto thread =
				_director ? dynamic_cast<ClientAppThread *>(_director->getApplication()) : nullptr;
		if (!thread) {
			Value result;
			result.setBool(false, "ok");
			result.setString("not a remote client", "error");
			done(sp::move(result));
			return;
		}

		auto info = Rc<sprt::window::WindowInfo>::create();
		auto name = req.getString("id");
		info->id = sprt::window::String(name.data(), name.size());
		info->rect = IRect(0, 0, int32_t(req.getInteger("width", 320)),
				int32_t(req.getInteger("height", 240)));
		info->appData = Rc<WindowSceneInfo>::create(
				[](NotNull<AppThread>, NotNull<core::RenderServerChannel>,
						const core::FrameConstraints &) -> Rc<Scene> {
			// Null falls through to the process-wide makeScene symbol -- this scene's own class.
			return nullptr;
		},
				[](NotNull<WindowSceneInfo> handle) {
			log::source().info("client", "window '", handle->getId(), "' is gone");
		});

		thread->createWindow(sp::move(info),
				[done = sp::move(done)](Status st, StringView id) mutable {
			Value result;
			result.setBool(st == Status::Ok, "ok");
			result.setInteger(int64_t(toInt(st)), "status");
			result.setString(id, "id");
			done(sp::move(result));
		});
	});

	/* Be late with the next frames on purpose: { ms, frames }.

	What the server does with a late frame -- drop the frame, keep the session -- cannot be
	observed otherwise, because a healthy client answers AcquireFrame at once. */
	inspector::
			addCommand(content, "client-frame-delay",
					"Be late with the next frames: { ms, frames, silent }; `silent` answers on "
					"time and " "then sends no input at all",
					[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		Value result;
		auto thread =
				_director ? dynamic_cast<ClientAppThread *>(_director->getApplication()) : nullptr;
		if (!thread) {
			result.setBool(false, "ok");
			result.setString("not a remote client", "error");
			done(sp::move(result));
			return;
		}
		auto ms = uint64_t(req.getInteger("ms", 3'000));
		auto frames = uint32_t(req.getInteger("frames", 1));
		if (req.getBool("silent")) {
			// Answer on time, then abandon the frame: the server's input deadline is a different
			// deadline from the one on the answer, so the test drives them apart.
			thread->setSilentFrames(frames);
		} else {
			thread->setFrameDelay(ms * 1'000, frames);
		}
		result.setBool(true, "ok");
		result.setInteger(int64_t(ms), "ms");
		result.setInteger(int64_t(frames), "frames");
		result.setBool(req.getBool("silent"), "silent");
		done(sp::move(result));
	});

	inspector::addCommand(content, "client-state",
			"What the client's window knows about itself: "
			"{ sceneWidth, sceneHeight, constraintsWidth, constraintsHeight, density, "
			"geomX, geomY, geomWidth, geomHeight, hasPosition, serverWm }",
			[this](Value &&, Function<void(Value &&)> &&done) {
		Value result;
		auto server = _director ? _director->getRenderServer() : nullptr;
		if (!server) {
			result.setBool(false, "ok");
			result.setString("no render session", "error");
			done(sp::move(result));
			return;
		}
		result.setBool(true, "ok");
		result.setDouble(_contentSize.width, "sceneWidth");
		result.setDouble(_contentSize.height, "sceneHeight");

		auto &c = server->getConstraints();
		result.setInteger(c.extent.width, "constraintsWidth");
		result.setInteger(c.extent.height, "constraintsHeight");
		result.setDouble(c.density, "density");

		auto &g = server->getWindowGeometry();
		result.setInteger(g.rect.x, "geomX");
		result.setInteger(g.rect.y, "geomY");
		result.setInteger(g.rect.width, "geomWidth");
		result.setInteger(g.rect.height, "geomHeight");
		result.setBool(g.hasPosition, "hasPosition");
		result.setBool(hasFlag(server->getWindowState(), WindowState::Focused), "focused");
		result.setBool(hasFlag(server->getWindowState(), WindowState::Pointer), "pointer");

		auto thread =
				_director ? dynamic_cast<ClientAppThread *>(_director->getApplication()) : nullptr;
		result.setBool(thread && thread->isAppMessagingSupported(), "appMessaging");
		// The server's window system as it announced it; its virtual windows must not change it
		if (auto info = thread ? thread->getServerInfo() : nullptr) {
			result.setString(remote::getWindowSubsystemName(info->wm), "serverWm");
		}
		auto &messages = result.emplace("appMessages");
		messages.setArray(Value::ArrayType());
		for (auto &it : getAppMessageLog()) { messages.addValue(it); }
		result.setString(_label ? _label->getString8() : StringView(), "label");
		done(sp::move(result));
	});

	/* A ReadyForNextFrame for any window id, straight onto the wire: the server declines one for a
	window this session may not draw into. */
	inspector::addCommand(content, "client-ready", "Ask the server for a frame of { window }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		Value result;
		auto thread =
				_director ? dynamic_cast<ClientAppThread *>(_director->getApplication()) : nullptr;
		auto conn = thread ? thread->getConnection() : nullptr;
		result.setBool(conn != nullptr, "ok");
		if (conn) {
			conn->sendCborMessage(remote::Domain::Window,
					toInt(remote::WindowCode::ReadyForNextFrame), Value(req.getInteger("window")));
		}
		done(sp::move(result));
	});

	inspector::addCommand(content, "client-stats",
			"Server frame telemetry as the client received it: "
			"{ lastFrameInterval, avgFrameInterval, lastFrameTime, drawVertexes, drawCalls, "
			"pixelsTotal, pixelsFilled }",
			[this](Value &&, Function<void(Value &&)> &&done) {
		Value result;
		if (!_director) {
			result.setBool(false, "ok");
			result.setString("no director", "error");
			done(sp::move(result));
			return;
		}
		result.setBool(true, "ok");

		auto t = _director->getRenderServer()->getFrameTiming();
		result.setInteger(int64_t(t.lastFrameInterval), "lastFrameInterval");
		result.setInteger(int64_t(t.avgFrameInterval), "avgFrameInterval");
		result.setInteger(int64_t(t.lastFrameTime), "lastFrameTime");

		auto &d = _director->getDrawStat();
		result.setInteger(int64_t(d.vertexes), "drawVertexes");
		result.setInteger(int64_t(d.drawCalls), "drawCalls");
		result.setInteger(int64_t(d.pixelsTotal), "pixelsTotal");
		result.setInteger(int64_t(d.pixelsFilled), "pixelsFilled");

		// What this client believes the server holds of its frame data
		auto thread = dynamic_cast<ClientAppThread *>(_director->getApplication());
		if (auto mirror = thread ? thread->getFrameDataMirror() : nullptr) {
			auto st = mirror->getStats();
			auto &fd = result.emplace("frameData");
			fd.setInteger(int64_t(st.entries), "entries");
			fd.setInteger(int64_t(st.bytes), "bytes");
			fd.setInteger(int64_t(st.budget), "budget");
			fd.setInteger(int64_t(st.epoch), "epoch");
			fd.setInteger(int64_t(st.stores), "stores");
			fd.setInteger(int64_t(st.references), "references");
			fd.setInteger(int64_t(st.drops), "drops");
			fd.setInteger(int64_t(st.inlined), "inlined");
			fd.setInteger(int64_t(st.resets), "resets");
		}
		done(sp::move(result));
	});
}

void ClientScene::registerTextCommand() {
	inspector::addCommand(getContent(), "client-text",
			"The client's text field: { text, cursor*, marked*, focused }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		auto input = args.getInteger("field") == 2 ? _secondInput : _input;
		Value result;
		if (!input) {
			result.setBool(false, "ok");
			result.setString("no text field", "error");
			done(sp::move(result));
			return;
		}
		result.setBool(true, "ok");
		result.setString(input->getText().str<Interface>(), "text");
		auto cursor = input->getCursor();
		result.setInteger(cursor.start, "cursorStart");
		result.setInteger(cursor.length, "cursorLength");
		auto marked = input->getMarked();
		result.setInteger(marked.start, "markedStart");
		result.setInteger(marked.length, "markedLength");
		result.setBool(input->isFocused(), "focused");
		result.setInteger(_accepts[args.getInteger("field") == 2 ? 1 : 0], "accepts");
		done(sp::move(result));
	});
}

void ClientScene::recordInput(StringView kind, const InputEvent &ev) {
	Value entry;
	entry.setString(kind, "kind");
	entry.setString(core::getInputEventName(ev.data.event), "event");
	if (ev.data.isPointEvent()) {
		entry.setInteger(int64_t(ev.data.id), "id");
		// the window's pixels, y up, as the event arrived; and the same point in the scene
		entry.setDouble(ev.data.input.x, "x");
		entry.setDouble(ev.data.input.y, "y");
		auto pt = getContent()->convertToNodeSpace(ev.currentLocation);
		entry.setDouble(pt.x, "sceneX");
		entry.setDouble(pt.y, "sceneY");
	} else if (ev.data.isKeyEvent()) {
		entry.setString(core::getInputKeyCodeName(ev.data.key.keycode), "key");
	}
	if (_inputLog.size() >= 32) {
		_inputLog.erase(_inputLog.begin());
	}
	_inputLog.emplace_back(sp::move(entry));
}

void ClientScene::registerInputCommand() {
	inspector::addCommand(getContent(), "client-input",
			"The last input events of the scene, oldest first: { clear? } -> { events }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		Value result;
		result.setBool(true, "ok");
		auto &events = result.emplace("events");
		events.setArray(Value::ArrayType());
		for (auto &it : _inputLog) { events.addValue(it); }
		if (req.getBool("clear")) {
			_inputLog.clear();
		}
		done(sp::move(result));
	});
	// The focused field owns text; the scene listener receives ordinary keys after blur.
	inspector::addCommand(getContent(), "client-field", "Focus, blur or replay an echo: { op, field? }",
			[this](Value &&args, Function<void(Value &&)> &&done) {
		const Value &req = args;
		auto input = req.getInteger("field") == 2 ? _secondInput : _input;
		Value result;
		if (input) {
			if (req.getString("op") == "echo") {
				auto manager = _director->getTextInputManager();
				auto state = manager->getState();
				state.serial = uint64_t(req.getInteger("request"));
				state.enabled = req.hasValue("enabled") ? req.getBool("enabled") : true;
				state.string = sprt::window::TextInputString::create(u"stale");
				manager->handleInputUpdate(state);
			} else if (req.getString("op") == "set") {
				if (req.hasValue("type")) {
					input->setInputType(TextInputType(req.getInteger("type")));
				}
				if (req.hasValue("layout")) {
					input->setInputHints(TextInputHints{TextInputLayout(req.getInteger("layout")),
						TextInputHintFlags(req.getInteger("flags")),
						TextInputReturn(req.getInteger("return"))});
				}
				if (req.hasValue("limit")) {
					input->setMaxChars(size_t(req.getInteger("limit")));
				}
				if (req.hasValue("text")) {
					input->setText(req.getString("text"));
				}
				if (req.hasValue("cursor")) {
					input->setCursor(TextCursor(uint32_t(req.getInteger("cursor")),
							uint32_t(req.getInteger("length"))));
				}
				if (req.hasValue("multiline")) {
					auto view = req.getBool("multiline") ? Rc<ui::TextView>::create() : nullptr;
					if (view) {
						input->blur();
						getContent()->removeChild(input);
						view->setContentSize(Size2(320, 96));
						view->setPosition(Vec2(48, 160));
						view->setCaretBlink(false);
						const size_t index = req.getInteger("field") == 2 ? 1 : 0;
						view->setEnterCallback([this, index] { ++_accepts[index]; });
						view->setNavigateCallback([this, index](bool) {
							if (auto next = index == 0 ? _secondInput : _input) {
								next->focus();
								return true;
							}
							return false;
						});
						input = getContent()->addChild(view, ZOrder(1));
						if (req.getInteger("field") == 2) {
							_secondInput = input;
						} else {
							_input = input;
						}
						input->focus();
					}
				}
				if (req.hasValue("next")) {
					input->setInputType(TextInputType::Text
							| (req.getBool("next") ? TextInputType::ReturnKeyNext
												   : TextInputType::ReturnKeyDone));
				}
			} else if (req.getString("op") == "blur") {
				input->blur();
				if (_inputListener) {
					_inputListener->setFocused();
				}
			} else {
				input->focus();
			}
		}
		result.setBool(input != nullptr, "ok");
		result.setBool(input && input->isFocused(), "focused");
		done(sp::move(result));
	});
}

void ClientScene::requestRemoteScreenshot() {
	if (!_director) {
		return;
	}
	auto server = _director->getRenderServer();
	if (!server) {
		return;
	}

	// Путь к итоговому PNG: переменная окружения XL_REMOTE_SCREENSHOT_FILE или значение по умолчанию.
	String path("remote-screenshot.png");
	if (const char *file = ::getenv("XL_REMOTE_SCREENSHOT_FILE")) {
		path = file;
	}

	log::source().info("ClientScene", "requesting remote screenshot -> ", path);

	// captureScreenshot на RemoteWindow уходит на сервер; колбэк вызовется, когда блок с пикселями
	// будет полностью получен обратно (см. ClientAppThread::loadExtensions -> deliverScreenshot).
	server->captureScreenshot([path](const core::ImageInfoData &info, BytesView data) {
		if (data.empty()) {
			log::source().error("ClientScene", "remote screenshot failed (no data)");
			return;
		}
		if (core::saveImage(FileInfo(path), info, data)) {
			log::source().info("ClientScene", "remote screenshot saved: ", path, " (", data.size(),
					" bytes, ", info.extent.width, "x", info.extent.height, ")");
		} else {
			log::source().error("ClientScene", "failed to save remote screenshot: ", path);
		}
	});
}

// Регистрируем ClientScene как основной класс сцены для приложения
// Под капотом:
// - Создаётся функция, сопоставляющая окно приложения и сцену
// - Эта функция регистрируется через механизм ShaderModule в качестве функции выбора сцены
DEFINE_PRIMARY_SCENE_CLASS(ClientScene)

} // namespace stappler::xenolith::client
