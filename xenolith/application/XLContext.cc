/**
 Copyright (c) 2025 Stappler Team <admin@stappler.org>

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

#include "XLContext.h"
#include "SPString.h"
#include "XLAppThread.h"
#include "XLServerAppThread.h"
#include "XLAppWindow.h"
#include "XLContextInfo.h"
#include "XLCoreEnum.h"
#include "XLDirector.h"
#include "XLScene.h"

#if MODULE_XENOLITH_BACKEND_VK
#include "XLVkInstance.h"
#endif

#if MODULE_XENOLITH_BACKEND_GLES
#include "XLGlesInstance.h"
#endif

#if MODULE_XENOLITH_BACKEND_SOFT
#include "XLSoftInstance.h"
#endif

#include <sprt/runtime/window/native_window.h>
#include <sprt/runtime/window/display_config.h>
#include <sprt/runtime/window/controller.h>
#include <sprt/runtime/window/clipboard.h>

#if MODULE_XENOLITH_FONT
#include "XLFontLocale.h"
#include "XLFontComponent.h"
#endif

#include "SPSharedModule.h"
#include "SPCoreCrypto.h"
#include "XLClientContext.h"
#include "XLRemoteWindow.h"

#include <dlfcn.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith {

ContentInitializer::ContentInitializer() { }

ContentInitializer::~ContentInitializer() { terminate(); }

ContentInitializer::ContentInitializer(ContentInitializer &&other) {
	pool = other.pool;
	tmpPool = other.tmpPool;
	init = other.init;

	other.tmpPool = nullptr;
	other.pool = nullptr;
	other.init = false;
}

ContentInitializer &ContentInitializer::operator=(ContentInitializer &&other) {
	terminate();

	pool = other.pool;
	tmpPool = other.tmpPool;
	init = other.init;

	other.tmpPool = nullptr;
	other.pool = nullptr;
	other.init = false;
	return *this;
}

bool ContentInitializer::initialize(int argc, const char *argv[]) {
	if (init) {
		return true;
	}

	pool = memory::pool::create(sprt::memory::self_contained_allocator);
	tmpPool = memory::pool::create(pool);

	int result = 0;
	if (!sp::initialize(argc, argv, result)) {
		init = false;
	} else {
		init = true;
	}
	return init;
}

void ContentInitializer::terminate() {
	if (pool) {
		memory::pool::destroy(tmpPool);
		memory::pool::destroy(pool);
		sp::terminate();

		tmpPool = nullptr;
		pool = nullptr;
		init = false;
	}
}

XL_DECLARE_EVENT_CLASS(Context, onNetworkStateChanged);
XL_DECLARE_EVENT_CLASS(Context, onThemeChanged);
XL_DECLARE_EVENT_CLASS(Context, onSystemNotification);
XL_DECLARE_EVENT_CLASS(Context, onMessageToken)
XL_DECLARE_EVENT_CLASS(Context, onRemoteNotification)

static int Context_runWithConfig(ContextConfig &&config, ContentInitializer &&init) {
	Rc<Context> ctx;

	auto makeConfigSymbol = SharedModule::acquireTypedSymbol<Context::SymbolMakeConfigSignature>(
			buildconfig::MODULE_APPCOMMON_NAME, Context::SymbolMakeConfigName);
	if (makeConfigSymbol) {
		makeConfigSymbol(config);
	}

	auto makeContextSymbol = SharedModule::acquireTypedSymbol<Context::SymbolMakeContextSignature>(
			buildconfig::MODULE_APPCOMMON_NAME, Context::SymbolMakeContextName);
	if (makeContextSymbol) {
		ctx = makeContextSymbol(move(config), sp::move(init));
	} else {
		ctx = Rc<Context>::create(move(config), sp::move(init));
	}

	if (!ctx) {
		log::source().error("Context", "Fail to create Context");
		return -1;
	}

	auto container = Rc<sprt::window::ContextContainer>::create();
	container->context = sprt::move(ctx);
	container->controller = container->context->getController();

	auto ret = container->controller->run(container);

#if SPRT_REF_DEBUG
	if (container->controller->getReferenceCount() > 1) {
		auto c = container->controller.get();
		container->controller = nullptr;

		c->foreachBacktrace([](uint64_t id, time_t t, const sprt::__pool_list<StringView> &list) {
			sprt::cout << "Ref:" << id << "\n";
			for (auto &it : list) {
				sprt::cout << it << "\n\n"; //
			}
		});
	}
#endif

	container = nullptr;

	return ret;
}

/* --connect: the same application as a client of a remote server. The window this process would
open is asked from the server instead, with the scene the makeScene symbol builds, and the process
ends with that window or with the connection. makeContext and makeAppThread do not apply: there is
no local Context. */
static int Context_runClient(ContextConfig &&config, ContentInitializer &&init) {
	auto initializer = sp::move(init);

	auto makeConfigSymbol = SharedModule::acquireTypedSymbol<Context::SymbolMakeConfigSignature>(
			buildconfig::MODULE_APPCOMMON_NAME, Context::SymbolMakeConfigName);
	if (makeConfigSymbol) {
		makeConfigSymbol(config);
	}

#if MODULE_XENOLITH_FONT
	auto setLocale = SharedModule::acquireTypedSymbol<decltype(&locale::setLocale)>(
			buildconfig::MODULE_XENOLITH_FONT_NAME, "locale::setLocale");
	if (setLocale) {
		if (!config.context || config.context->userLanguage.empty()) {
			setLocale(sprt::platform::getOsLocale());
		} else {
			setLocale(config.context->userLanguage);
		}
	}
#endif

	auto ctx = Rc<ClientContext>::create(sp::move(config.context));
	if (!ctx) {
		log::source().error("Context", "Fail to create ClientContext");
		return -1;
	}
	ctx->setServerAddress(config.connectAddress);
	if (!config.serverSpki.empty()) {
		ctx->setServerFingerprint(config.serverSpki);
	}

	// The key comes from the launch token of whoever started this process; it is not left in the
	// environment of anything this process starts.
	if (auto env = ::getenv("XL_LAUNCH_TOKEN")) {
		auto h = crypto::Sha512::perform(StringView(env));
		ctx->setBearerKey(BytesView(h.data(), h.size()));
		::unsetenv("XL_LAUNCH_TOKEN");
	} else {
#if DEBUG
		ctx->setBearerKey(remote::getDevBearerKey());
#else
		log::source().error("Context",
				"--connect needs XL_LAUNCH_TOKEN: a release build carries no development key");
		return 1;
#endif
	}

	ctx->setWindowConnectedCallback([](NotNull<RemoteWindow>) { return true; });

	auto window = config.window ? sp::move(config.window) : Rc<sprt::window::WindowInfo>::alloc();
	ctx->setServerInfoCallback([window = sp::move(window)](NotNull<ClientAppThread> thread,
									   const remote::PeerInfo &) mutable {
		if (!window) {
			return; // asked once per connection
		}
		if (!thread->isWindowCreationSupported()) {
			log::source().error("Context", "the server does not open windows on request");
			thread->stop();
			return;
		}
		ClientAppThread *app = thread.get();
		window->appData = Rc<WindowSceneInfo>::create(
				[](NotNull<AppThread>, NotNull<core::RenderServerChannel>,
						const core::FrameConstraints &) -> Rc<Scene> {
			return nullptr; // the makeScene symbol, as for a local window
		},
				[app](NotNull<WindowSceneInfo>) { app->stop(); });
		thread->createWindow(sp::move(window), [](Status st, StringView id) {
			if (st != Status::Ok) {
				log::source().error("Context",
						"the server refused the window: ", sprt::status::getStatusName(st));
			} else {
				log::source().info("Context", "window '", id, "' granted by the server");
			}
		});
	});

	ctx->run();
	return 0;
}

int Context::run(int argc, const char **argv) {
	auto runWithConfig = [&](ContextConfig &&config, ContentInitializer &&init) -> int {
		if (hasFlag(config.flags, CommonFlags::Help)) {
			auto printHelpSymbol = SharedModule::acquireTypedSymbol<SymbolPrintHelpSignature>(
					buildconfig::MODULE_APPCOMMON_NAME, SymbolPrintHelpName);
			if (printHelpSymbol) {
				printHelpSymbol(config, argc, argv);
			} else {
				auto appName = filepath::lastComponent(StringView(argv[0]));

				sprt::cout << appName << " <options>:\n";
				ContextConfig::getCommandLineParser().describe(
						[&](StringView str) { sprt::cout << str; });

				auto helpString = SharedModule::acquireTypedSymbol<SymbolHelpStringSignature>(
						buildconfig::MODULE_APPCOMMON_NAME, SymbolHelpStringName);
				if (helpString) {
					sprt::cout << helpString << "\n";
				}
			}
			return 0;
		}

		if (hasFlag(config.flags, CommonFlags::Verbose)) {
			sprt::cerr << " Current work dir: " << stappler::filesystem::currentDir<Interface>()
					   << "\n";
			sprt::cerr << " Options: " << stappler::data::EncodeFormat::Pretty << config.encode()
					   << "\n";
		}

		if (!config.connectAddress.empty()) {
			return Context_runClient(sp::move(config), sp::move(init));
		}
		return Context_runWithConfig(sp::move(config), sp::move(init));
	};

	ContentInitializer init;
	init.initialize(argc, argv);

	auto cfgSymbol = SharedModule::acquireTypedSymbol<SymbolParseConfigCmdSignature>(
			buildconfig::MODULE_APPCOMMON_NAME, SymbolParseConfigCmdName);
	if (cfgSymbol) {
		return runWithConfig(cfgSymbol(argc, argv), sp::move(init));
	} else {
		return runWithConfig(ContextConfig(argc, argv), sp::move(init));
	}
}

int Context::run(NativeContextHandle *ctx) {
	auto cfgSymbol = SharedModule::acquireTypedSymbol<SymbolParseConfigNativeSignature>(
			buildconfig::MODULE_APPCOMMON_NAME, SymbolParseConfigNativeName);
	if (cfgSymbol) {
		return Context_runWithConfig(cfgSymbol(ctx), ContentInitializer());
	} else {
		return Context_runWithConfig(ContextConfig(ctx), ContentInitializer());
	}
}

Context::Context() { }

Context::~Context() {
	_controller = nullptr;
	_initializer.terminate();
}

bool Context::init(ContextConfig &&info, ContentInitializer &&init) {
	_initializer = sp::move(init);
	_initializer.initialize(0, nullptr);

	memory::context ctx(_initializer.pool);

	_info = info.context;

	auto engineMask = sprt::dispatch::QueueEngine::Any;
#if ANDROID
	engineMask = sprt::dispatch::QueueEngine::EPoll;
#endif

#if SPRT_HOSTED_RTOS
	engineMask = sprt::dispatch::QueueEngine::None;
#endif

	_looper = sprt::dispatch::Looper::acquire(sprt::dispatch::LooperInfo{
		.workersCount = info.context->mainThreadsCount,
		.engineMask = engineMask,
	});

	_controller = sprt::window::ContextController::create(this, move(info), _looper);

	if (!_controller) {
		log::source().error("Context", "Fail to create ContextController");
		return false;
	}

	// Route runtime window diagnostics into the app log, so scene-side log capture sees them.
	_controller->setWindowDiagSink(
			[](StringView line) { log::source().debug("WindowDiag", line); });

#if MODULE_XENOLITH_FONT
	auto setLocale = SharedModule::acquireTypedSymbol<decltype(&locale::setLocale)>(
			buildconfig::MODULE_XENOLITH_FONT_NAME, "locale::setLocale");
	if (setLocale) {
		if (_info->userLanguage.empty()) {
			setLocale(sprt::platform::getOsLocale());
		} else {
			setLocale(_info->userLanguage);
		}
	}
#endif

	return true;
}

void Context::performOnThread(Function<void()> &&func, Ref *target, bool immediate,
		StringView tag) const {
	_looper->performOnThread(sp::move(func), target, immediate, tag);
}

bool Context::isCursorSupported(WindowCursor cursor, bool serverSide) const {
	return _controller->isCursorSupported(cursor, serverSide);
}

WindowCapabilities Context::getWindowCapabilities() const { return _controller->getCapabilities(); }

bool Context::isDialogSupported(sprt::window::DialogType type) const {
	return _controller->isDialogSupported(type);
}

Status Context::readFromClipboard(sprt::window::Function<void(Status, BytesView, StringView)> &&cb,
		sprt::window::Function<StringView(SpanView<StringView>)> &&tcb, Ref *target) {
	auto request = Rc<sprt::window::ClipboardRequest>::create();
	request->dataCallback = sp::move(cb);
	request->typeCallback = sp::move(tcb);
	request->target = target;

	return _controller->readFromClipboard(sp::move(request));
}

Status Context::openDialog(NotNull<sprt::dispatch::Looper> target,
		Rc<sprt::window::DialogRequest> &&req) {
	if (_looper->isOnThisThread()) {
		return _controller->openDialog(target, sp::move(req));
	}

	// Off the context thread the answer is delivered through the completion, as for a real dialog.
	performOnThread(
			[this, target = Rc<sprt::dispatch::Looper>(target), req = sp::move(req)]() mutable {
		_controller->openDialog(target, sp::move(req));
	}, this);
	return Status::Ok;
}

Status Context::cancelDialog(NotNull<sprt::window::DialogRequest> req) {
	if (_looper->isOnThisThread()) {
		return _controller->cancelDialog(req);
	}
	performOnThread([this, req = Rc<sprt::window::DialogRequest>(req)]() mutable {
		_controller->cancelDialog(req);
	}, this);
	return Status::Ok;
}

Status Context::probeClipboard(sprt::window::Function<void(Status, SpanView<StringView>)> &&cb,
		Ref *ref) {
	auto probe = Rc<sprt::window::ClipboardProbe>::create();
	probe->typeCallback = sp::move(cb);
	probe->target = ref;
	return _controller->probeClipboard(sp::move(probe));
}

Status Context::writeToClipboard(sprt::window::Function<sprt::window::Bytes(StringView)> &&cb,
		SpanView<String> types, Ref *ref, StringView label) {
	auto data = Rc<sprt::window::ClipboardData>::create();
	data->label = label.str<sprt::window::String>();
	data->encodeCallback = sp::move(cb);

	sprt::window::Vector<sprt::window::String> vecTypes;
	for (auto &it : types) { vecTypes.emplace_back(StringView(it).str<sprt::window::String>()); }

	data->types = sp::move(vecTypes);
	data->owner = ref;

	return _controller->writeToClipboard(move(data));
}

Status Context::writeToClipboard(Rc<sprt::window::ClipboardData> &&data) {
	return _controller->writeToClipboard(sp::move(data));
}

void Context::handleConfigurationChanged(Rc<ContextInfo> &&info) { _info = move(info); }

void Context::handleGraphicsLoaded(NotNull<sprt::window::gapi::Loop> loop) {
	_loop = static_cast<core::Loop *>(loop.get());
	_loop->run();
#if MODULE_XENOLITH_FONT
	auto createFontComponent =
			SharedModule::acquireTypedSymbol< decltype(&font::FontComponent::createFontComponent)>(
					buildconfig::MODULE_XENOLITH_FONT_NAME, "FontComponent::createFontComponent");
	if (createFontComponent) {
		if (auto comp = createFontComponent(this)) {
			addComponent(move(comp));
		}
	}
#endif
}

Value Context::saveStateValue() const { return Value(); }

Bytes Context::saveState() const {
	auto stateData = saveStateValue();
	if (stateData) {
		auto comp = data::write(stateData, EncodeFormat::CborCompressed);
		return Bytes(comp.data(), comp.data() + comp.size());
	}
	return Bytes();
}

void Context::handleAppThreadCreated(NotNull<AppThread>) {
	log::source().info("Context", "handleAppThreadCreated");
}
void Context::handleAppThreadDestroyed(NotNull<AppThread>) {
	log::source().info("Context", "handleAppThreadDestroyed");
}
void Context::handleAppThreadUpdate(NotNull<AppThread>, const UpdateTime &time) {
	// log::source().info("Context", "handleAppThreadUpdate");
}

core::SwapchainConfig Context::handleAppWindowSurfaceUpdate(NotNull<AppWindow> w,
		const SurfaceInfo &info, bool fastMode) {
	SwapchainConfig ret;
	ret.extent = info.currentExtent;
	ret.imageCount = sprt::max(uint32_t(3), info.minImageCount);
	if (w->isVirtual()) {
		// The ring a compositor reads from; see AppWindow::VirtualSwapchainImageCount.
		ret.imageCount = sprt::max(AppWindow::VirtualSwapchainImageCount, info.minImageCount);
	}

	ret.presentMode = core::PresentMode::Unsupported;

	auto windowInfo = w->getInfo();

	core::PresentMode preferredPresentMode =
			windowInfo ? windowInfo->preferredPresentMode : core::PresentMode::Mailbox;
	core::ImageFormat imageFormat =
			windowInfo ? windowInfo->imageFormat : core::ImageFormat::Undefined;
	core::ColorSpace colorSpace =
			windowInfo ? windowInfo->colorSpace : core::ColorSpace::SRGB_NONLINEAR_KHR;

	// if we do not know format - use defaults
	if (imageFormat == core::ImageFormat::Undefined) {
		// Direct-KMS embed (Pi / QEMU Display): prefer RGB565 when offered (half the scanout
		// bandwidth of RGBA8). Desktop WM paths keep their own default.
		const bool embedDisplay = w->getSurfaceBackend() == sprt::window::SurfaceBackend::Display;
		if (embedDisplay) {
			imageFormat = core::ImageFormat::R5G6B5_UNORM_PACK16;
		} else {
			imageFormat = core::ImageFormat::R8G8B8A8_UNORM;
		}
	}
	log::source().info("Context", "handleAppWindowSurfaceUpdate: preferred format=",
			core::getImageFormatName(imageFormat), " / ", core::getColorSpaceName(colorSpace));

	if (preferredPresentMode != core::PresentMode::Unsupported) {
		for (auto &it : info.presentModes) {
			if (it == preferredPresentMode) {
				ret.presentMode = it;
				break;
			}
		}
	}

	if (ret.presentMode == core::PresentMode::Unsupported) {
		log::source().info("Context", "handleAppWindowSurfaceUpdate: fail to set up with ",
				core::getPresentModeName(preferredPresentMode), " PresentMode, fallback to ",
				core::getPresentModeName(info.presentModes.front()));
		ret.presentMode = info.presentModes.front();
	}

	// use Immediate mode as fastest for quick transitions (like on manual window resize)
	if (ret.presentMode != core::PresentMode::Mailbox) {
		if (sprt::find(info.presentModes.begin(), info.presentModes.end(),
					core::PresentMode::Immediate)
				!= info.presentModes.end()) {
			ret.presentModeFast = core::PresentMode::Immediate;
		}
	}

	auto it = info.formats.begin();
	while (it != info.formats.end()) {
		if (it->first == imageFormat && it->second == colorSpace) {
			break;
		} else {
			++it;
		}
	}

	if (it == info.formats.end()) {
		ret.imageFormat = info.formats.front().first;
		ret.colorSpace = info.formats.front().second;
		log::
				source()
						.info("Context",
								"handleAppWindowSurfaceUpdate: fail to find "
								"(imageFormat:colorspace) pair " "for a window, fallback to (",
								core::getImageFormatName(ret.imageFormat), ":",
								core::getColorSpaceName(ret.colorSpace), ")");
	} else {
		ret.imageFormat = it->first;
		ret.colorSpace = it->second;
	}

	/* A non-rectangular window must be blended: user-space decorations round the corners and draw a
	shadow, and an undecorated Popup/Tooltip is sized exactly to its panel, so a `border-radius`
	leaves corners outside the shape. Blending is requested, not required: without compositor
	support (`supportedCompositeAlpha`) the window stays opaque and corners show the clear
	colour. */
	const bool shaped = windowInfo
			&& (hasFlag(windowInfo->flags, WindowCreationFlags::UserSpaceDecorations)
					|| windowInfo->type == WindowType::Popup
					|| windowInfo->type == WindowType::Tooltip);

	if (shaped && hasFlag(info.supportedCompositeAlpha, core::CompositeAlphaFlags::Premultiplied)) {
		ret.alpha = core::CompositeAlphaFlags::Premultiplied;
	} else if (shaped
			&& hasFlag(info.supportedCompositeAlpha, core::CompositeAlphaFlags::Postmultiplied)) {
		ret.alpha = core::CompositeAlphaFlags::Postmultiplied;
	} else if (hasFlag(info.supportedCompositeAlpha, core::CompositeAlphaFlags::Opaque)) {
		ret.alpha = core::CompositeAlphaFlags::Opaque;
	} else if (hasFlag(info.supportedCompositeAlpha, core::CompositeAlphaFlags::Inherit)) {
		ret.alpha = core::CompositeAlphaFlags::Inherit;
	}

	ret.transfer =
			(info.supportedUsageFlags & core::ImageUsage::TransferDst) != core::ImageUsage::None;

	if (ret.presentMode == core::PresentMode::Mailbox) {
		ret.imageCount = sprt::max(uint32_t(3), ret.imageCount);
	}

	ret.transform = info.currentTransform;

	if (info.fullscreenHandle && info.fullscreenMode != core::FullScreenExclusiveMode::Default) {
		ret.fullscreenMode = info.fullscreenMode;
		ret.fullscreenHandle = info.fullscreenHandle;
	}

	return ret;
}

void Context::handleNativeWindowCreated(NotNull<NativeWindow> w) {
	log::source().info("Context", "handleNativeWindowCreated");

	if (auto appWindow = makeAppWindow(w)) {
		w->setAppWindow(move(appWindow));
	} else {
		log::source().error("Context", "Fail to create AppWindow for NativeWindow");
	}
}

void Context::handleNativeWindowDestroyed(NotNull<NativeWindow> w) {
	log::source().info("Context", "handleNativeWindowDestroyed");
	auto appWindow = w->getAppWindow();
	if (appWindow) {
		appWindow->close(true);
	}
}

void Context::handleNativeWindowConstraintsChanged(NotNull<NativeWindow> w,
		core::UpdateConstraintsFlags flags) {
	log::source().info("Context", "handleNativeWindowConstraintsChanged ", toInt(flags));

	auto appWindow = static_cast<AppWindow *>(w->getAppWindow());
	if (appWindow) {
		appWindow->updateConstraints(flags);
	}
}

void Context::handleNativeWindowGeometryChanged(NotNull<NativeWindow> w) {
	auto appWindow = static_cast<AppWindow *>(w->getAppWindow());
	if (appWindow) {
		appWindow->notifyWindowGeometry();
	}
}

void Context::handleNativeWindowInputEvents(NotNull<NativeWindow> w,
		Vector<core::InputEventData> &&events) {
	auto appWindow = static_cast<AppWindow *>(w->getAppWindow());
	if (appWindow) {
		appWindow->handleInputEvents(sp::move(events));
	}
}

void Context::handleNativeWindowTextInput(NotNull<NativeWindow> w,
		const core::TextInputState &state) {
	auto appWindow = static_cast<AppWindow *>(w->getAppWindow());
	if (appWindow) {
		appWindow->handleTextInput(state);
	}
}

void Context::handleNativeWindowDrop(NotNull<NativeWindow> w, core::DropEvent &&ev) {
	auto appWindow = static_cast<AppWindow *>(w->getAppWindow());
	if (appWindow) {
		appWindow->handleDropEvent(sp::move(ev));
	} else {
		ev.offer->refuse(ev.phase);
	}
}

void Context::handleSystemNotification(SystemNotification note) {
	log::source().info("Context", "handleSystemNotification");
	for (auto &it : _components) { it.second->handleSystemNotification(this, note); }

	onSystemNotification(this, toInt(note));
}

void Context::handleWillDestroy() {
	log::source().info("Context", "handleWillDestroy");
	for (auto &it : _components) { it.second->handleDestroy(this); }
	_components.clear();

	_controller = nullptr;

	if (_loop) {
		_loop->stop();
		_loop = nullptr;
	}
}

void Context::handleDidDestroy() { log::source().info("Context", "handleDidDestroy"); }

void Context::handleWillStop() {
	log::source().info("Context", "handleWillStop");
	if (_running) {
		_running = false;
		for (auto &it : _components) { it.second->handleStop(this); }
	}
}

void Context::handleDidStop() {
	log::source().info("Context", "handleDidStop");
	if (_application) {
		_application->stop();
		_application->waitStopped();
		_application = nullptr;
	}
}

void Context::handleWillPause() {
	log::source().info("Context", "handleWillPause");
	for (auto &it : _components) { it.second->handlePause(this); }
}
void Context::handleDidPause() { log::source().info("Context", "handleDidPause"); }

void Context::handleWillResume() { log::source().info("Context", "handleWillResume"); }

void Context::handleDidResume() {
	log::source().info("Context", "handleDidResume");
	for (auto &it : _components) { it.second->handleResume(this); }
}

void Context::handleWillStart() {
	log::source().info("Context", "handleWillStart");
	_application = makeAppThread();
}

void Context::handleDidStart() {
	log::source().info("Context", "handleDidStart");
	if (!_running) {
		for (auto &it : _components) { it.second->handleStart(this); }

		_application->run();

		_running = true;
	}
}

void Context::handleNetworkStateChanged(NetworkFlags flags) {
	for (auto &it : _components) { it.second->handleNetworkStateChanged(flags); }

	if (_application) {
		_application->handleNetworkStateChanged(flags);
	}

	onNetworkStateChanged(this, toInt(flags));

	if (_application) {
		_application->wakeup();
	}
}

void Context::handleThemeInfoChanged(const ThemeInfo &info) {
	for (auto &it : _components) { it.second->handleThemeInfoChanged(info); }

	if (_application) {
		_application->handleThemeInfoChanged(info);
	}

	onThemeChanged(this, encodeThemeInfo(info));

	if (_application) {
		_application->wakeup();
	}
}

bool Context::configureWindow(NotNull<WindowInfo> w) {
	// A virtual window has no capabilities of its own (see sprt::window::VirtualWindow), whatever
	// the controller's windows have: no frame to draw the decorations of, no display to own.
	auto caps = hasFlag(w->flags, WindowCreationFlags::Virtual) ? WindowCapabilities::None
																: _controller->getCapabilities();

	for (auto flag : sp::flags(w->flags)) {
		switch (flag) {
		case WindowCreationFlags::UserSpaceDecorations:
			if (!hasFlag(caps, WindowCapabilities::UserSpaceDecorations)) {
				log::source().warn("Context",
						"WindowCreationFlags::UserSpaceDecorations is not supported");
				w->flags &= ~WindowCreationFlags::UserSpaceDecorations;
			}
			break;
		case WindowCreationFlags::DirectOutput:
			if (!hasFlag(caps, WindowCapabilities::DirectOutput)) {
				log::source().warn("Context", "WindowCreationFlags::DirectOutput is not supported");
				w->flags &= ~WindowCreationFlags::DirectOutput;
			}
			break;
		case WindowCreationFlags::PreferServerSideDecoration: break;
		case WindowCreationFlags::PreferNativeDecoration: break;
		case WindowCreationFlags::PreferServerSideCursors: break;
		default: break;
		}
	}

	// Drop an icon the platform will not use, so backends need not check the capability and
	// encodeWindowInfo reports what the window got. Not a warning: apps set icons unconditionally.
	if (w->icon && !hasFlag(caps, WindowCapabilities::WindowIcon)) {
		w->icon = nullptr;
	}

	return true;
}

void Context::createWindow(Rc<WindowInfo> &&info, Function<void(Status, StringView)> &&complete) {
	performOnThread([this, info = move(info), complete = move(complete)]() mutable {
		auto app = _application;
		if (!app) { return; }
		// Window requests already queued on the context thread can outlive its running state.
		auto status = _running && _controller ? _controller->createWindow(Rc<WindowInfo>(info))
				: Status::ErrorCancelled;
		if (status != Status::Ok) {
			if (status != Status::ErrorCancelled) {
				log::source().error("Context",
						"Fail to create native window: ", sprt::status::getStatusName(status));
			}

			// This frame holds the last reference to an app-thread payload that may own scene-graph
			// objects. Do not release it here: hand it back so its close callback answers the
			// opener.
			if (auto payload = info->takeAppData()) {
				app->performOnAppThread([payload = move(payload)]() mutable {
					if (auto sceneInfo = dynamic_cast<WindowSceneInfo *>(payload.get())) {
						sceneInfo->fireClose();
					}
					payload = nullptr;
				}, this);
			}
		}

		if (complete) {
			auto id = status == Status::Ok ? info->id : String();
			app->performOnAppThread(
					[complete = move(complete), status, id = move(id)]() mutable {
				complete(status, id);
			}, this);
		}
	}, this);
}

void Context::updateMessageToken(BytesView tok) {
	if (tok != _messageToken) {
		onMessageToken(this, _messageToken);
	}
}

void Context::receiveRemoteNotification(Value &&val) { onRemoteNotification(this, move(val)); }

Rc<ScreenInfo> Context::getScreenInfo() const { return _controller->getScreenInfo(); }

void Context::openUrl(StringView str) { _controller->openUrl(str); }

Rc<sprt::window::gapi::Instance> Context::makeInstance(
		NotNull<sprt::window::gapi::InstanceInfo> info) {
	Rc<sprt::window::gapi::InstanceInfo> instanceInfo;
#if MODULE_XENOLITH_BACKEND_VK
	if (info->api == core::InstanceApi::Vulkan) {
		instanceInfo = Rc<sprt::window::gapi::InstanceInfo>::alloc();
		instanceInfo->api = info->api;
		instanceInfo->backend = info->backend;

		auto instanceBackendInfo = Rc<vk::InstanceBackendInfo>::create();
		instanceBackendInfo->setup = [this](vk::InstanceData &data, const vk::InstanceInfo &info) {
			auto supportInfo = _controller->getSupportInfo();

			data.enableBackends = supportInfo.backendMask;

			auto ctxInfo = getInfo();

			data.applicationName = ctxInfo->appName;
			data.applicationVersion = ctxInfo->appVersion;
			data.checkPresentationSupport = [this](const vk::Instance *inst,
													VkPhysicalDevice device, uint32_t queueIdx) {
				auto supportInfo = _controller->getSupportInfo();
				vk::SurfaceBackendMask ret;

#if defined(VK_KHR_wayland_surface)
				if (supportInfo.backendMask.test(toInt(vk::SurfaceBackend::Wayland))) {
					if (supportInfo.wayland.display) {
						auto supports = inst->vkGetPhysicalDeviceWaylandPresentationSupportKHR(
								device, queueIdx, (struct wl_display *)supportInfo.wayland.display);
						if (supports) {
							ret.set(toInt(vk::SurfaceBackend::Wayland));
						}
					}
				}
#endif

#if defined(VK_KHR_xcb_surface)
				if (supportInfo.backendMask.test(toInt(vk::SurfaceBackend::Xcb))) {
					if (supportInfo.xcb.connection) {
						auto supports = inst->vkGetPhysicalDeviceXcbPresentationSupportKHR(device,
								queueIdx, (xcb_connection_t *)supportInfo.xcb.connection,
								supportInfo.xcb.visual_id);
						if (supports) {
							ret.set(toInt(vk::SurfaceBackend::Xcb));
						}
					}
				}
#endif

#if defined(VK_KHR_android_surface)
				if (supportInfo.backendMask.test(toInt(vk::SurfaceBackend::Android))) {
					ret.set(toInt(vk::SurfaceBackend::Android));
				}
#endif

#if defined(VK_KHR_win32_surface)
				if (supportInfo.backendMask.test(toInt(vk::SurfaceBackend::Win32))) {
					auto supports =
							inst->vkGetPhysicalDeviceWin32PresentationSupportKHR(device, queueIdx);
					if (supports) {
						ret.set(toInt(vk::SurfaceBackend::Win32));
					}
				}
#endif

#if defined(VK_MVK_macos_surface)
				if (supportInfo.backendMask.test(toInt(vk::SurfaceBackend::MacOS))) {
					ret.set(toInt(vk::SurfaceBackend::MacOS));
				}
#endif

#if defined(VK_EXT_metal_surface)
				if (supportInfo.backendMask.test(toInt(vk::SurfaceBackend::Metal))) {
					ret.set(toInt(vk::SurfaceBackend::Metal));
				}
#endif

#if defined(VK_KHR_display)
				if (supportInfo.backendMask.test(toInt(vk::SurfaceBackend::Display))) {
					// Direct-display presentation is supported if the device drives
					// at least one display through VK_KHR_display.
					uint32_t ndisplays = 0;
					inst->vkGetPhysicalDeviceDisplayPropertiesKHR(device, &ndisplays, nullptr);
					// Software/headless drivers (lavapipe) report 0 displays but can
					// still drive the KMS connector the window system opened, which we
					// acquire through its fd. See Instance::createDisplayPlaneSurface().
					if (ndisplays > 0 || supportInfo.display.fd >= 0) {
						ret.set(toInt(vk::SurfaceBackend::Display));
					}
				}
#endif
				return ret;
			};
			return true;
		};

		instanceInfo->backend = move(instanceBackendInfo);
	}
#endif

#if MODULE_XENOLITH_BACKEND_WEBGPU
	if (!instanceInfo && info->api == core::InstanceApi::WebGPU) {
		instanceInfo = Rc<sprt::window::gapi::InstanceInfo>::alloc();
		instanceInfo->api = info->api;
		instanceInfo->flags = info->flags;
	}
#endif

#if MODULE_XENOLITH_BACKEND_MTL
	if (!instanceInfo && info->api == core::InstanceApi::Metal) {
		instanceInfo = Rc<sprt::window::gapi::InstanceInfo>::alloc();
		instanceInfo->api = info->api;
		instanceInfo->flags = info->flags;
	}
#endif

#if MODULE_XENOLITH_BACKEND_SOFT
	if (!instanceInfo && info->api == core::InstanceApi::Software) {
		instanceInfo = Rc<sprt::window::gapi::InstanceInfo>::alloc();
		instanceInfo->api = info->api;
		instanceInfo->flags = info->flags;
	}
#endif

#if MODULE_XENOLITH_BACKEND_GLES
	if (!instanceInfo && info->api == core::InstanceApi::GLES) {
		instanceInfo = Rc<sprt::window::gapi::InstanceInfo>::alloc();
		instanceInfo->api = info->api;
		instanceInfo->flags = info->flags;

		// EGL picks both its display and its window surface from the window system handles, so
		// the instance needs the same support snapshot the Vulkan branch consumes.
		auto instanceBackendInfo = Rc<gles::InstanceBackendInfo>::create();
		instanceBackendInfo->supportInfo = _controller->getSupportInfo();
		instanceInfo->backend = move(instanceBackendInfo);
	}
#endif

	if (instanceInfo) {
		return core::Instance::create(move(instanceInfo));
	}
	return nullptr;
}

Rc<sprt::window::gapi::Loop> Context::makeLoop(NotNull<sprt::window::gapi::Instance> instance,
		NotNull<sprt::window::gapi::LoopInfo> info) {
	Rc<sprt::window::gapi::LoopInfo> loopInfo;
#if MODULE_XENOLITH_BACKEND_VK
	if (instance->getApi() == core::InstanceApi::Vulkan) {
		loopInfo = Rc<sprt::window::gapi::LoopInfo>::alloc();
		loopInfo->deviceIdx = info->deviceIdx;
		loopInfo->defaultFormat = info->defaultFormat;

		// Headless, or a window system without a single Vulkan surface backend (an Embox
		// framebuffer: frames are copied into its CPU buffers, see AppWindow::makeSurface). Either
		// way nothing is presented through a queue, and VK_KHR_swapchain is not needed.
		auto isHeadless = hasFlag(getInfo()->flags, ContextFlags::Headless)
				|| !_controller->getSupportInfo().backendMask.any();
		auto data = Rc<vk::LoopBackendInfo>::alloc();
		data->deviceSupportCallback = [isHeadless](const vk::DeviceInfo &dev) {
			if (isHeadless) {
				return true;
			} else {
				return dev.supportsPresentation()
						&& sprt::find(dev.availableExtensions.begin(),
								   dev.availableExtensions.end(),
								   String(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
						!= dev.availableExtensions.end();
			}
		};
		data->deviceExtensionsCallback = [isHeadless](
												 const vk::DeviceInfo &dev) -> Vector<StringView> {
			Vector<StringView> ret;
			if (!isHeadless) {
				ret.emplace_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

				// The VK_KHR_display swapchain path (Mesa wsi_common_drm) calls vkGetMemoryFdKHR
				// and the DRM modifier queries unconditionally; they are null unless those device
				// extensions are enabled, so enable them when advertised (harmless for windowed
				// surfaces).
				auto has = [&](const char *ext) {
					return sprt::find(dev.availableExtensions.begin(),
								   dev.availableExtensions.end(), String(ext))
							!= dev.availableExtensions.end();
				};
				for (auto ext : {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
						 VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
						 VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
						 VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME}) {
					if (has(ext)) {
						ret.emplace_back(ext);
					}
				}
			}
			return ret;
		};
		loopInfo->backend = data;
	}
#endif

#if MODULE_XENOLITH_BACKEND_WEBGPU
	if (!loopInfo && instance->getApi() == core::InstanceApi::WebGPU) {
		loopInfo = Rc<sprt::window::gapi::LoopInfo>::alloc();
		loopInfo->deviceIdx = info->deviceIdx;
		loopInfo->defaultFormat = info->defaultFormat;
	}
#endif

#if MODULE_XENOLITH_BACKEND_MTL
	if (!loopInfo && instance->getApi() == core::InstanceApi::Metal) {
		loopInfo = Rc<sprt::window::gapi::LoopInfo>::alloc();
		loopInfo->deviceIdx = info->deviceIdx;
		loopInfo->defaultFormat = info->defaultFormat;
	}
#endif

#if MODULE_XENOLITH_BACKEND_SOFT
	if (!loopInfo && instance->getApi() == core::InstanceApi::Software) {
		loopInfo = Rc<sprt::window::gapi::LoopInfo>::alloc();
		loopInfo->deviceIdx = info->deviceIdx;
		loopInfo->defaultFormat = info->defaultFormat;

		auto data = Rc<soft::LoopBackendInfo>::alloc();
		data->asyncRaster = hasFlag(getInfo()->flags, ContextFlags::AsyncRasterization);
		loopInfo->backend = data;
	}
#endif

#if MODULE_XENOLITH_BACKEND_GLES
	if (!loopInfo && instance->getApi() == core::InstanceApi::GLES) {
		loopInfo = Rc<sprt::window::gapi::LoopInfo>::alloc();
		loopInfo->deviceIdx = info->deviceIdx;
		loopInfo->defaultFormat = info->defaultFormat;
	}
#endif

	if (loopInfo) {
		return static_cast<core::Instance *>(instance.get())->makeLoop(_looper, move(loopInfo));
	}
	return nullptr;
}

Rc<ServerAppThread> Context::makeAppThread() {
	auto makeAppThreadSymbol =
			SharedModule::acquireTypedSymbol<Context::SymbolMakeAppThreadSignature>(
					buildconfig::MODULE_APPCOMMON_NAME, Context::SymbolMakeAppThreadName);
	if (makeAppThreadSymbol) {
		auto thread = makeAppThreadSymbol(this);
		if (auto serverThread = dynamic_cast<ServerAppThread *>(thread.get())) {
			return serverThread;
		} else {
			slog().error("Context",
						"Fail to create thread with function provided, fallback to default "
						"AppThread");
		}
	}

	// Default (local / single-process) app thread is the server side: it owns the windows and runs
	// the in-process Director client.
	return Rc<ServerAppThread>::create(this);
}

Rc<AppWindow> Context::makeAppWindow(NotNull<NativeWindow> w) {
	return _application ? Rc<AppWindow>::create(this, _application, w) : Rc<AppWindow>();
}

void Context::initializeComponent(NotNull<ContextComponent> comp) { }

} // namespace stappler::xenolith
