/**
 Copyright (c) 2025 Stappler Team <admin@stappler.org>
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

#include "XLAppWindow.h"
#include "SPCore.h"
#include "XLAppThread.h"
#include "XLContextInfo.h"
#include "XLCoreEnum.h"
#include "XLCorePresentationEngine.h"
#include "XLCoreDevice.h"
#include "XlCoreMonitorInfo.h"
#include "director/XLDirector.h"
#include "input/XLInputDispatcher.h"
#include "XLServerAppThread.h"
#include "resources/XLFrameCapture.h"
#include <sprt/runtime/window/virtual_window.h>

#include <stdlib.h> // getenv

#if MODULE_XENOLITH_BACKEND_VK
#include "XLVkInstance.h"
#include "XLVkSwapchain.h"
#include "XLVkHeadlessPresentation.h"
#endif

#if MODULE_XENOLITH_BACKEND_WEBGPU
#include "XLWgpuInstance.h"
#include "XLWgpuPresentation.h"
#endif

#if MODULE_XENOLITH_BACKEND_MTL
#include "XLMtlInstance.h"
#include "XLMtlPresentation.h"
#endif

#if MODULE_XENOLITH_BACKEND_SOFT
#include "XLSoftInstance.h"
#include "XLSoftPresentation.h"
#include "XLSoftHeadlessPresentation.h"
#endif

#if MODULE_XENOLITH_BACKEND_GLES
#include "XLGlesInstance.h"
#include "XLGlesHeadlessPresentation.h"
#include "XLGlesWindowedPresentation.h"
#endif

namespace STAPPLER_VERSIONIZED stappler::xenolith {

XL_DECLARE_EVENT_CLASS(AppWindow, onWindowState);

AppWindow::~AppWindow() { log::source().info("AppWindow", "~AppWindow"); }

bool AppWindow::init(NotNull<Context> ctx, NotNull<ServerAppThread> app, NotNull<NativeWindow> w) {
	_context = ctx;
	_application = app;
	_window = w;
	_info = const_cast<WindowInfo *>(_window->getInfo());
	_capabilities = _window->getInfo()->capabilities;
	_windowId = StringView(_window->getInfo()->id).str<String>();

	// Take the application's payload off the WindowInfo here: the WindowInfo is destroyed on the
	// context thread, but the payload holds app-thread objects (an Rc move is thread-safe). It goes
	// back to the app thread in end().
	if (auto data = _window->takeAppData()) {
		_sceneInfo = static_cast<WindowSceneInfo *>(data.get());
		if (_sceneInfo) {
			_sceneInfo->setChannel(this);
		} else {
			log::source().error("AppWindow", "WindowInfo::appData is not a WindowSceneInfo");
		}
	}

	// Before the engine: its first swapchain asks for the source as it is created.
	if (isVirtual()) {
		_planeSource = Rc<core::PlaneSource>::create();
	}

	auto loop = static_cast<core::Loop *>(_context->getGlLoop());
	auto opts = w->getPreferredOptions();
#if MODULE_XENOLITH_BACKEND_VK
	// A window system with CPU buffers and nothing else (an Embox framebuffer): Vulkan renders into
	// the headless pseudo-swapchain and copies every frame out (see makeSurface).
	if (loop->getInstance()->getApi() == core::InstanceApi::Vulkan
			&& w->getSurfaceInterfaceInfo().backend == sprt::window::SurfaceBackend::Surface) {
		opts.headless = true;
	}
#endif

	_presentationEngine = loop->makePresentationEngine(this, opts);

	return _presentationEngine != nullptr;
}

void AppWindow::runWithQueue(const Rc<core::Queue> &queue) {
	// attachRenderQueue defers this to the context thread, and an auxiliary window can be dismissed
	// before then; starting the engine on a closing window strands a swapchain and breaks
	// presenting.
	if (!_window || !_presentationEngine || _inCloseRequest) {
		log::source().debug("WindowDiag", "runWithQueue skipped (dismissed) id=", _windowId);
		return;
	}

	if (!_presentationEngine->isRunning()) {
		// Every non-Root window maps before its first present. Popup/Tooltip need a placed window
		// for hit-testing and dismiss monitors. Dialog/Utility avoid the deferred map, which breaks
		// presenting for surviving windows when two deferred decorated windows exist and one is
		// torn down. Root defers, so it does not show an unpainted window at startup.
		const auto type = _window->getInfo()->type;
		if (type != sprt::window::WindowType::Root) {
			_window->mapWindow();
		} else {
			_mapOnFirstFrame = true;
		}

		_presentationEngine->run();
		_presentationEngine->scheduleNextImage(nullptr);
	}
}

void AppWindow::run() {
	auto c = _presentationEngine->getFrameConstraints();
	// Canvas publishes its initial state before AppWindow exists. Native windows deliver
	// their state transitions through the event queue.
	const auto state = _window
					&& _window->getSurfaceInterfaceInfo().backend
							== sprt::window::SurfaceBackend::Canvas
			? _window->getInfo()->state
			: WindowState::None;
	_application->performOnAppThread([this, c, state]() mutable {
		if (_state == WindowState::None) {
			_state = state;
		}
		// _client is set by Director::init (during makeDirector below), before the initial scene
		// runs, so queue announcements reach the client.
		_director = _application->handleAppWindowCreated(this, c);
	}, this);
}

void AppWindow::update(core::PresentationUpdateFlags flags) {
	if (_presentationEngine) {
		_presentationEngine->update(flags);
	}
}

void AppWindow::releaseSceneInfo() {
	if (!_sceneInfo) {
		return;
	}
	// Destroyed on the app thread: it holds scene-graph objects captured by the opener. `this` is
	// not captured, the window may be gone by then.
	_application->performOnAppThread([sceneInfo = move(_sceneInfo)]() mutable {
		sceneInfo->setChannel(nullptr);
		sceneInfo->fireClose();
		sceneInfo = nullptr;
	}, _application);
	_sceneInfo = nullptr;
}

void AppWindow::end() {
	_preparedFrame = nullptr;
	if (!_presentationEngine) {
		// The engine never came up (or end() ran twice); the payload still has to be released on
		// the app thread.
		releaseSceneInfo();
		synchronizeClose();
		return;
	}

	auto engine = move(_presentationEngine);
	_presentationEngine = nullptr;

	if (engine) {
		engine->end();
	}

	// Nothing will be published any more; a reader still holding a frame keeps just that one.
	if (_planeSource) {
		_planeSource->clear();
	}

	// Preserve final window capabilities; on Android they decide whether the Director is preserved.
	if (_window) {
		_capabilities = _window->getInfo()->capabilities;
	}

	_application->performOnAppThread([this, engine = move(engine)]() mutable {
		_client = nullptr; // the Director (client endpoint) is being destroyed below
		// Still set here: the application finds the window's records by its scene info.
		_application->handleAppWindowDestroyed(this, sp::move(_director));
		if (auto sceneInfo = sp::move(_sceneInfo)) {
			// Every teardown route (own close, parent cascade, WM dismiss) reaches here, so the
			// opener's callback fires here.
			sceneInfo->setChannel(nullptr);
			sceneInfo->fireClose();
		}
		_context->performOnThread([this, engine = move(engine)]() mutable {
			if (_syncClose) {
				engine->synchronizeClose();
			}
			engine = nullptr;
			synchronizeClose();
		}, this);
		_director = nullptr;
	}, this);
}

void AppWindow::close(bool graceful) {
	if (_inCloseRequest) {
		return;
	}

	if (_context->getLooper()->isOnThisThread() && _presentationEngine
			&& _presentationEngine->getOptions().syncConstraintsUpdate) {
		_syncClose = true;
	}

	_inCloseRequest = true;

	// Auxiliary windows use the same teardown path: the EndOfLife handshake below makes the app
	// thread release the window before the engine goes away.
	_context->performOnThread([this, w = Rc<NativeWindow>(_window), graceful] {
		if (w) {
			if (!w->close()) {
				_application->performOnAppThread([this] {
					_context->performOnThread([this] { synchronizeClose(); }, this);
					_inCloseRequest = false;
				}, this);
				return;
			}
		}

		if (!graceful) {
			end();
			// As in both branches below: the native window is on its way out, and what end() sets
			// in motion (the Director's teardown cancels text input) reaches _window afterwards.
			_window = nullptr;
		} else if (_presentationEngine) {
			_presentationEngine->updateConstraints(core::UpdateConstraintsFlags::EndOfLife,
					[this, w = Rc<NativeWindow>(w)](bool) {
				end();
				_window = nullptr;
			});
		} else {
			end();
			_window = nullptr;
		}
	}, this, true);

	if (_syncClose) {
		_context->getLooper()->run();
		_syncClose = true;
		_window = nullptr;
	}
}

void AppWindow::hide() {
	// Auxiliary windows are not pooled, so a dismiss is just a graceful close.
	close(true);
}

void AppWindow::setContentExtent(Extent2 extent) {
	_context->performOnThread([this, extent] {
		if (_window && _window->setContentExtent(extent)) {
			if (_presentationEngine) {
				_presentationEngine->updateConstraints(core::UpdateConstraintsFlags::WindowResized);
			}
		}
	}, this);
}

uint64_t AppWindow::getSharedWindowId() const {
	auto objs = _application ? _application->getSharedObjects() : nullptr;
	return objs ? objs->get(const_cast<AppWindow *>(this)) : 0;
}

void AppWindow::handleInputEvents(Vector<InputEventData> &&events) {
	if (!_presentationEngine) {
		return;
	}

	if (_context->getLooper()->isOnThisThread()) {
		for (auto &it : events) {
			if (it.event == core::InputEventName::WindowState) {
				handleContextStateUpdate(it.window.state);
			}
		}
	}

	for (auto &event : events) {
		if (event.trace.origin && !event.trace.host) {
			event.trace.host = sp::platform::nanoclock(ClockType::Monotonic);
		}
	}
	_application->performOnAppThread([this, events = sp::move(events)]() mutable {
		if (!_client) {
			return;
		}
		// Window-state bookkeeping owned by AppWindow (state mirror + app-side event),
		// then dispatch the whole batch to the client endpoint of the render session.
		for (auto &event : events) {
			if (event.event == InputEventName::WindowState) {
				_state = event.window.state;
				onWindowState(this,
						Value({
							pair("state", Value(toInt(event.window.state))),
							pair("changes", Value(toInt(event.window.changes))),
						}));
			}
		}
		_client->handleInputEvents(getSharedWindowId(), sp::move(events));
		if (_automaticInputFrames && _client->wantsFrameOnInput()) {
			setReadyForNextFrame();
		}
	}, this, true);
}

void AppWindow::handleNativeInputEvents(Vector<InputEventData> &&events) {
	// Not handleInputEvents(): enter at the native window, so events pass through
	// NativeWindow::handleInputEvents (pointer bookkeeping, text-input interception) first; it
	// calls back into handleInputEvents() through the controller.
	_context->performOnThread([this, events = sp::move(events)]() mutable {
		if (_window) {
			_window->handleInputEvents(sp::move(events));
		}
	}, this);
}

void AppWindow::setTextInputOcclusion(uint64_t serial, const core::TextInputOcclusion &coverage) {
	if (_client) {
		_client->handleTextInputOcclusion(getSharedWindowId(), serial, coverage);
	}
	setReadyForNextFrame();
}

void AppWindow::handleTextInput(const TextInputState &state) {
	if (!_presentationEngine) {
		return;
	}

	_application->performOnAppThread([this, state = state]() mutable {
		if (_client) {
			_client->handleTextInput(getSharedWindowId(), state);
		}
	}, this, true);
	setReadyForNextFrame();
}

void AppWindow::handleDropEvent(core::DropEvent &&ev) {
	if (!_presentationEngine) {
		ev.offer->refuse(ev.phase);
		return;
	}

	_application->performOnAppThread([this, ev = sp::move(ev)]() mutable {
		if (!_client) {
			ev.offer->refuse(ev.phase);
			return;
		}
		_client->handleDropEvent(getSharedWindowId(), sp::move(ev));
		// Drop targets are found in the hit-test registry of the last committed frame
		setReadyForNextFrame();
	}, this, true);
}

void AppWindow::handleNativeDropEvent(core::DropEvent &&ev) {
	// Through the native window, as a backend reports it: the controller's modal block applies
	_context->performOnThread([this, ev = sp::move(ev)]() mutable {
		if (_window) {
			_window->handleDropEvent(sp::move(ev));
		} else if (ev.offer) {
			ev.offer->refuse(ev.phase);
		}
	}, this);
}

const WindowInfo *AppWindow::getInfo() const { return _info; }

sprt::window::SurfaceBackend AppWindow::getSurfaceBackend() const {
	if (_window) {
		return _window->getSurfaceInterfaceInfo().backend;
	}
	return sprt::window::SurfaceBackend::Surface;
}

core::ImageInfo AppWindow::getSwapchainImageInfo(const core::SwapchainConfig &cfg) const {
	core::ImageInfo swapchainImageInfo;
	swapchainImageInfo.format = cfg.imageFormat;
	swapchainImageInfo.flags = core::ImageFlags::None;
	swapchainImageInfo.imageType = core::ImageType::Image2D;
	swapchainImageInfo.extent = Extent3(cfg.extent.width, cfg.extent.height, 1);
	swapchainImageInfo.arrayLayers = core::ArrayLayers(1);
	swapchainImageInfo.usage = core::ImageUsage::ColorAttachment;
	if (cfg.transfer) {
		swapchainImageInfo.usage |= core::ImageUsage::TransferDst;
	}
	// Frame capture requires presented images readable by the pass that drew them; selectConfig()
	// requests this where the surface allows it.
	if (cfg.transferSrc) {
		swapchainImageInfo.usage |= core::ImageUsage::TransferSrc;
	}
	// The distortion passes read the settled scene both at this pixel and at displaced coordinates.
	swapchainImageInfo.usage |= core::ImageUsage::Sampled | core::ImageUsage::InputAttachment;
	return swapchainImageInfo;
}

core::SurfaceInfo AppWindow::getSurfaceOptions(const core::Device &dev,
		NotNull<core::Surface> surface) const {
	if (_window) {
		auto ifaceInfo = _window->getSurfaceInterfaceInfo();
		auto info = surface->getSurfaceOptions(dev, ifaceInfo.fullscreenMode,
				ifaceInfo.fullscreenHandle);
		if (info.fullscreenHandle == ifaceInfo.fullscreenHandle
				&& info.fullscreenMode == ifaceInfo.fullscreenMode) {
			return _window->getSurfaceOptions(sp::move(info));
		} else {
			return _window->getSurfaceOptions(surface->getSurfaceOptions(dev,
					sprt::window::FullScreenExclusiveMode::Default, nullptr));
		}
	}
	return core::SurfaceInfo();
}

core::ImageViewInfo AppWindow::getSwapchainImageViewInfo(const core::ImageInfo &image) const {
	core::ImageViewInfo info;
	switch (image.imageType) {
	case core::ImageType::Image1D: info.type = core::ImageViewType::ImageView1D; break;
	case core::ImageType::Image2D: info.type = core::ImageViewType::ImageView2D; break;
	case core::ImageType::Image3D: info.type = core::ImageViewType::ImageView3D; break;
	}

	return image.getViewInfo(info);
}

core::SwapchainConfig AppWindow::selectConfig(const core::SurfaceInfo &cfg, bool fastMode) {
	auto c = _context->handleAppWindowSurfaceUpdate(this, cfg, fastMode);

	// Ask for readable presented images where offered. Vulkan guarantees only ColorAttachment for
	// swapchain images, so a refusal is normal (FrameCapture has a fallback); logged since it
	// varies by driver and compositor.
	c.transferSrc = hasFlag(cfg.supportedUsageFlags, core::ImageUsage::TransferSrc);

	// XL_NO_SWAPCHAIN_TRANSFER_SRC=1 pretends the surface refused, to exercise the offscreen path.
	if (auto value = ::getenv("XL_NO_SWAPCHAIN_TRANSFER_SRC")) {
		if (StringView(value) != "0") {
			c.transferSrc = false;
		}
	}

	if (!c.transferSrc) {
		log::source()
				.info("AppWindow",
						"Surface does not support TransferSrc on presented images: frame capture "
						"will need " "an offscreen frame");
	}

	// preserve selected config for app thread
	_application->performOnAppThread([this, c, fastMode] {
		_appSwapchainConfig = c;
		if (fastMode && _appSwapchainConfig.presentModeFast != core::PresentMode::Unsupported) {
			_appSwapchainConfig.presentMode = _appSwapchainConfig.presentModeFast;
		}
	}, this);
	return c;
}

void AppWindow::acquireFrameData(NotNull<core::PresentationFrame> frame,
		Function<void(NotNull<core::PresentationFrame>)> &&cb) {
	// Tag the frame remote up front, on the presentation thread, so the engine tracks it for
	// connection-reset cleanup while it awaits the client's reply. Read the atomic mirror, not
	// `_client`, which is written on the app thread.
	if (_clientIsRemote.load(sprt::memory_order_acquire)) {
		frame->markRemote();
	}

	if (_preparedFrame && !frame->hasFlag(core::PresentationFrame::OffscreenTarget)) {
		auto prepare = sp::move(_preparedFrame);
		if (_preparedClientGeneration == _renderClientGeneration.load(sprt::memory_order_acquire)
				&& prepare(*frame)) {
			// Let the presentation engine schedule image acquisition before submitting.
			_context->performOnThread([frame = Rc<core::PresentationFrame>(frame), cb = sp::move(cb)]() mutable {
				cb(frame);
			}, this, false);
			return;
		}
	}

	_application->performOnAppThread(
			[this, frame = Rc<core::PresentationFrame>(frame), cb = sp::move(cb),
					req = Rc<core::FrameRequest>(frame->getRequest())]() mutable {
		auto proxy = Rc<core::LocalFrameRequestProxy>::create(req);
		if (_client && proxy) {
			_client->acquireFrame(getSharedWindowId(), proxy,
					[guard = Rc<AppWindow>(this), frame, cb = sp::move(cb)](bool success) mutable {
				guard->_context->performOnThread(
						[frame = move(frame), cb = sp::move(cb)]() mutable {
					cb(frame); //
				}, guard);
			});
		} else {
			// No client (or proxy): the window is mid-teardown or never got a Director. Invalidate
			// the frame so the completion runs; dropping it would wedge EndOfLife.
			log::source().debug("WindowDiag", "acquireFrameData dropped id=", _windowId);
			_context->performOnThread([frame = move(frame)]() mutable {
				if (frame) {
					frame->invalidate();
				}
			}, this);
		}
	},
			this);
}

void AppWindow::handleFrameReady(NotNull<core::PresentationFrame> frame) {
	_firstFrameCompleted = true;
	if (_mapOnFirstFrame && !_inCloseRequest && _window) {
		_mapOnFirstFrame = false;
		_window->mapWindow();
	}
	if (_window) {
		_window->handleFrameReady(frame->getInfo());
	}
}

void AppWindow::handleFramePresented(NotNull<core::PresentationFrame> frame) {
	// The window is told either way: a refused image still ends the frame for the window system.
	if (_window) {
		_window->handleFramePresented(frame->getInfo());
	}

	if (_clientWantsPresented.load(sprt::memory_order_acquire)) {
		_application->performOnAppThread(
				[this, order = frame->getFrameOrder(), presented = frame->getInfo().presented] {
			if (_client && _client->wantsFramePresented()) {
				if (presented) {
					_client->handleFramePresented(order);
				} else {
					_client->handleFrameDeclined(getSharedWindowId());
				}
			}
		}, this);
	}
}

void AppWindow::handleSwapchainUpdated(const core::FrameConstraints &c) {
	if (_window) {
		_window->handleSwapchainUpdated(c);
	}
}

Rc<core::Surface> AppWindow::makeSurface(NotNull<core::Instance> cinstance) {
#if MODULE_XENOLITH_BACKEND_WEBGPU
	if (cinstance->getApi() == core::InstanceApi::WebGPU) {
		auto ifaceInfo = _window->getSurfaceInterfaceInfo();
		auto instance = static_cast<webgpu::Instance *>(cinstance.get());

		WGPUSurfaceDescriptor desc = WGPU_SURFACE_DESCRIPTOR_INIT;

		WGPUSurfaceSourceXCBWindow xcbSrc = WGPU_SURFACE_SOURCE_XCB_WINDOW_INIT;
		WGPUSurfaceSourceWaylandSurface waylandSrc = WGPU_SURFACE_SOURCE_WAYLAND_SURFACE_INIT;

		switch (ifaceInfo.backend) {
		case sprt::window::SurfaceBackend::Xcb:
			xcbSrc.connection = ifaceInfo.xcb.connection;
			xcbSrc.window = ifaceInfo.xcb.window;
			desc.nextInChain = &xcbSrc.chain;
			break;
		case sprt::window::SurfaceBackend::Wayland:
			waylandSrc.display = ifaceInfo.wayland.display;
			waylandSrc.surface = ifaceInfo.wayland.surface;
			desc.nextInChain = &waylandSrc.chain;
			break;
		case sprt::window::SurfaceBackend::Canvas:
			desc.nextInChain = nullptr; // the JS binding returns the OffscreenCanvas surface
			break;
		default:
			log::source().error("AppWindow",
					"Surface backend is not supported for WebGPU: ", toInt(ifaceInfo.backend));
			return nullptr;
		}

		auto surface = wgpuInstanceCreateSurface(instance->getInstance(), &desc);
		if (!surface) {
			log::source().error("AppWindow", "Fail to create WGPUSurface");
			return nullptr;
		}

		return Rc<webgpu::Surface>::create(instance, surface);
	}
#endif

#if MODULE_XENOLITH_BACKEND_MTL
	if (cinstance->getApi() == core::InstanceApi::Metal) {
		auto ifaceInfo = _window->getSurfaceInterfaceInfo();
		if (ifaceInfo.backend != sprt::window::SurfaceBackend::Metal || !ifaceInfo.metal.layer) {
			log::source().error("AppWindow",
					"Surface backend is not supported for Metal: ", toInt(ifaceInfo.backend));
			return nullptr;
		}

		return Rc<mtl::Surface>::create(static_cast<mtl::Instance *>(cinstance.get()),
				ifaceInfo.metal.layer, this);
	}
#endif

#if MODULE_XENOLITH_BACKEND_SOFT
	if (cinstance->getApi() == core::InstanceApi::Software) {
		auto instance = static_cast<soft::Instance *>(cinstance.get());
		auto ifaceInfo = _window->getSurfaceInterfaceInfo();

		if (ifaceInfo.backend == sprt::window::SurfaceBackend::Headless) {
			// No window system: the surface is synthesized from the window extent and backs a
			// pseudo-swapchain of ordinary bitmaps.
			return Rc<soft::HeadlessSurface>::create(instance, _window->getExtent(), this);
		}

		if (ifaceInfo.backend == sprt::window::SurfaceBackend::Display) {
			log::source().error("AppWindow",
					"Direct-display (KMS) presentation is not implemented for the software "
					"backend: it needs dumb buffers and page flipping, which the DRM binding does "
					"not carry yet");
			return nullptr;
		}

		// Otherwise use the window system's CPU buffers, so the rasterizer writes directly into
		// what is presented. A window system without them returns null; there is no copying
		// fallback.
		auto software = _window->makeSoftwareSurface();
		if (!software) {
			log::source()
					.error("AppWindow",
							"Window system cannot provide a CPU-writable buffer for the software "
							"backend " "(surface backend ",
							toInt(ifaceInfo.backend), ")");
			return nullptr;
		}

		return Rc<soft::Surface>::create(instance, sp::move(software), this);
	}
#endif

#if MODULE_XENOLITH_BACKEND_GLES
	if (cinstance->getApi() == core::InstanceApi::GLES) {
		auto instance = static_cast<gles::Instance *>(cinstance.get());
		auto ifaceInfo = _window->getSurfaceInterfaceInfo();

		if (ifaceInfo.backend == sprt::window::SurfaceBackend::Headless) {
			// No window system: the surface is synthesized from the window extent and backs a
			// pseudo-swapchain of GL textures.
			return Rc<gles::HeadlessSurface>::create(instance, _window->getExtent(), this);
		}

		if (ifaceInfo.backend == sprt::window::SurfaceBackend::Wayland) {
			// The device's EGL display was opened on the session's wl_display, so the surface is
			// the wl_surface itself and the swapchain builds an EGLWindowSurface from it.
			return Rc<gles::WindowedSurface>::create(instance, ifaceInfo.backend,
					ifaceInfo.wayland.display, ifaceInfo.wayland.surface, _window->getExtent(),
					this);
		}

		if (ifaceInfo.backend == sprt::window::SurfaceBackend::Xcb) {
			return Rc<gles::WindowedSurface>::create(instance, ifaceInfo.backend,
					ifaceInfo.xcb.connection, reinterpret_cast<void *>(ifaceInfo.xcb.window),
					_window->getExtent(), this);
		}

		log::source().error("AppWindow",
				"Windowed presentation is not implemented for the GLES backend: surface backend ",
				toInt(ifaceInfo.backend));
		return nullptr;
	}
#endif

#if MODULE_XENOLITH_BACKEND_VK
	auto info = _window->getSurfaceInterfaceInfo();
	if (cinstance->getApi() != core::InstanceApi::Vulkan) {
		return nullptr;
	}

	auto instance = static_cast<vk::Instance *>(cinstance.get());

	if (info.backend == sprt::window::SurfaceBackend::Headless) {
		// No window system: the surface is synthesized from the window extent and backs a
		// pseudo-swapchain of ordinary device images.
		return Rc<vk::HeadlessSurface>::create(instance, _window->getExtent(), this);
	}

	if (info.backend == sprt::window::SurfaceBackend::Surface) {
		// The window system has CPU buffers only (an Embox framebuffer): the same pseudo-swapchain,
		// with every presented frame copied into them. init() picked the headless engine for it.
		auto software = _window->makeSoftwareSurface();
		if (!software) {
			log::source().error("AppWindow",
					"Window system has neither a Vulkan surface nor CPU buffers");
			return nullptr;
		}
		return Rc<vk::HeadlessSurface>::create(instance, _window->getExtent(), this,
				sp::move(software));
	}

	VkSurfaceKHR surface = VK_NULL_HANDLE;

	switch (info.backend) {
	case sprt::window::SurfaceBackend::Android: {

#if defined(VK_KHR_android_surface)
		VkAndroidSurfaceCreateInfoKHR createInfo{
			VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
			nullptr,
			0,
			(ANativeWindow *)info.android.window,
		};

		if (instance->vkCreateAndroidSurfaceKHR(instance->getInstance(), &createInfo, nullptr,
					&surface)
				!= VK_SUCCESS) {
			return nullptr;
		}
#endif
		break;
	}
	case sprt::window::SurfaceBackend::Xcb: {
#if defined(VK_KHR_xcb_surface)
		VkXcbSurfaceCreateInfoKHR createInfo{
			VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR,
			nullptr,
			0,
			(xcb_connection_t *)info.xcb.connection,
			info.xcb.window,
		};
		if (instance->vkCreateXcbSurfaceKHR(instance->getInstance(), &createInfo, nullptr, &surface)
				!= VK_SUCCESS) {
			return nullptr;
		}
#endif
		break;
	}
	case sprt::window::SurfaceBackend::Wayland: {
#if defined(VK_KHR_wayland_surface)
		VkWaylandSurfaceCreateInfoKHR createInfo{
			VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
			nullptr,
			0,
			(struct wl_display *)info.wayland.display,
			(struct wl_surface *)info.wayland.surface,
		};
		auto ret = instance->vkCreateWaylandSurfaceKHR(instance->getInstance(), &createInfo,
				nullptr, &surface);
		if (ret != VK_SUCCESS) {
			return nullptr;
		}
#endif
		break;
	}
	case sprt::window::SurfaceBackend::Win32: {
#if defined(VK_KHR_win32_surface)
		VkWin32SurfaceCreateInfoKHR createInfo{
			VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
			nullptr,
			0,
			info.windows.hinstance,
			info.windows.hwnd,
		};

		if (instance->vkCreateWin32SurfaceKHR(instance->getInstance(), &createInfo, nullptr,
					&surface)
				!= VK_SUCCESS) {
			return nullptr;
		}
#endif
		break;
	}
	case sprt::window::SurfaceBackend::Metal: {
#if defined(VK_EXT_metal_surface)
		VkMetalSurfaceCreateInfoEXT createInfo{
			VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT,
			nullptr,
			0,
			info.metal.layer,
		};

		if (instance->vkCreateMetalSurfaceEXT(instance->getInstance(), &createInfo, nullptr,
					&surface)
				!= VK_SUCCESS) {
			return nullptr;
		}
#endif
		break;
	}
	case sprt::window::SurfaceBackend::Display: {
#if defined(VK_KHR_display)
		// Direct-to-display (no window system): create a plane surface on the connector the window
		// system opened, at the mode it resolved, both from info.display, not WindowInfo.
		surface = instance->createDisplayPlaneSurface(info);
		if (surface == VK_NULL_HANDLE) {
			return nullptr;
		}
#endif
		break;
	}
	default: break;
	}

	if (surface != VK_NULL_HANDLE) {
		return Rc<vk::Surface>::create(instance, surface, this);
	}
#endif
	slog().error("XcbWindow", "No available GAPI found for a surface");
	return nullptr;
}

core::FrameConstraints AppWindow::exportConstraints(uint64_t &serial) const {
	auto c = _window->exportConstraints(serial);
	_application->performOnAppThread([this, c] {
		const_cast<sprt::window::FrameConstraints &>(_appFrameConstraints) = c;
	}, const_cast<AppWindow *>(this));

	// A resize changes geometry too, and both are read here on the context thread, so the geometry
	// mirror is updated in the same pass.
	notifyWindowGeometry();
	return c;
}

void AppWindow::notifyWindowGeometry() const {
	if (!_window) {
		return;
	}

	auto geometry = _window->getWindowGeometry();
	_application->performOnAppThread([this, geometry] {
		if (_appWindowGeometry == geometry) {
			// Nothing moved or resized; compared here since the context thread has no copy of the
			// mirror.
			return;
		}
		// The mirror is `const` to readers; this is the single writer, on the app thread (as with
		// _appFrameConstraints).
		const_cast<sprt::window::WindowGeometry &>(_appWindowGeometry) = geometry;
		if (_client) {
			_client->handleWindowGeometryChanged(getSharedWindowId(), geometry);
		}
	}, const_cast<AppWindow *>(this));
}

void AppWindow::setFrameOrder(uint64_t frameOrder) {
	if (_window) {
		_window->setFrameOrder(frameOrder);
	}
}

void AppWindow::updateConstraints(core::UpdateConstraintsFlags flags) {
	_context->performOnThread([this, flags] {
		// While closing, only EndOfLife may touch the engine: a resize deprecate here would
		// recreate a swapchain on a window that is already tearing down.
		if (_inCloseRequest && !hasFlag(flags, core::UpdateConstraintsFlags::EndOfLife)) {
			return;
		}
		if (_presentationEngine) {
			_presentationEngine->updateConstraints(flags);
		}
	}, this, true);
}

void AppWindow::setReadyForNextFrame() {
	_context->performOnThread([this] {
		if (_inCloseRequest) {
			return;
		}
		if (_presentationEngine) {
			_presentationEngine->setReadyForNextFrame();
		}
	}, this, true);
}

void AppWindow::setPreparedFrame(Function<bool(core::PresentationFrame &)> &&prepare) {
	const auto generation = _renderClientGeneration.load(sprt::memory_order_acquire);
	_context->performOnThread([this, generation, prepare = sp::move(prepare)]() mutable {
		if (_inCloseRequest || !_presentationEngine
				|| generation != _renderClientGeneration.load(sprt::memory_order_acquire)) {
			return;
		}
		_preparedClientGeneration = generation;
		_preparedFrame = sp::move(prepare);
		_presentationEngine->setReadyForNextFrame();
	}, this, true);
}

bool AppWindow::isVirtual() const {
	return _info && hasFlag(_info->flags, WindowCreationFlags::Virtual);
}

void AppWindow::setVirtualState(core::WindowState mask, bool value) {
	if (!isVirtual()) {
		log::source().warn("AppWindow", "setVirtualState: '", _windowId, "' is not virtual");
		return;
	}
	_context->performOnThread([this, mask, value] {
		// Created for the flag by the controller itself, so the cast is the type (see
		// ContextController::createWindow).
		if (_window) {
			static_cast<sprt::window::VirtualWindow *>(_window)->updateVirtualState(mask, value);
		}
	}, this);
}

void AppWindow::setExternalDisplayLink(bool value) {
	_context->performOnThread([this, value] {
		if (_presentationEngine) {
			_presentationEngine->setFollowDisplayLinkBarrier(value);
		}
	}, this);
}

void AppWindow::emitDisplayLink() {
	// The presentation engine lives on the context thread; update() is called from wherever its
	// caller is, which for a compositor is not that thread.
	_context->performOnThread([this] {
		if (_inCloseRequest) {
			return;
		}
		if (_presentationEngine) {
			_presentationEngine->update(core::PresentationUpdateFlags::DisplayLink);
		}
	}, this, true);
}

void AppWindow::invalidateRemoteFrames() {
	_context->performOnThread([this] {
		if (_presentationEngine) {
			_presentationEngine->invalidateRemoteFrames();
		}
	}, this);
}

void AppWindow::setRenderClient(core::RenderClientChannel *c) {
	core::RenderServerChannel::setRenderClient(c);
	// Publish after the base has stored the pointer, so a presentation-thread reader that sees the
	// flag also sees everything the app thread wrote before it.
	_clientIsRemote.store(c && c->isRemote(), sprt::memory_order_release);
	_clientWantsPresented.store(c && c->wantsFramePresented(), sprt::memory_order_release);
	_renderClientGeneration.fetch_add(1, sprt::memory_order_release);
}

void AppWindow::resetForRenderClientChange() {
	_context->performOnThread([this] {
		if (_preparedClientGeneration != _renderClientGeneration.load(sprt::memory_order_acquire)) {
			_preparedFrame = nullptr;
		}
		if (_presentationEngine) {
			_presentationEngine->resetForRenderClientChange();
		}
	}, this);
}

bool AppWindow::waitUntilFrame() {
	if (!_context->getLooper()->isOnThisThread()) {
		return false;
	}

	if (_presentationEngine) {
		return _presentationEngine->waitUntilFramePresentation();
	}
	return false;
}

void AppWindow::setPresentationOnDemand(bool value) {
	_context->performOnThread([this, value] {
		if (_presentationEngine) {
			_presentationEngine->setRenderOnDemand(value);
		}
	}, this, true);
}

bool AppWindow::isPresentationOnDemand() const {
	return _presentationEngine ? _presentationEngine->isRenderOnDemand() : false;
}

void AppWindow::setPresentationFrameInterval(uint64_t value) {
	_context->performOnThread([this, value] {
		if (_presentationEngine) {
			_presentationEngine->setTargetFrameInterval(value);
		}
	}, this, true);
}

uint64_t AppWindow::getPresentationFrameInterval() const {
	return _presentationEngine ? _presentationEngine->getTargetFrameInterval() : 0;
}

// --- core::RenderServerChannel (client -> server) ---

void AppWindow::compileRenderQueue(const Rc<core::Queue> &queue, Function<void(bool)> &&cb) {
	static_cast<core::Loop *>(_context->getGlLoop())->compileQueue(queue, sp::move(cb));
}

void AppWindow::compileResource(Rc<core::Resource> &&res, Function<void(bool)> &&cb, bool preload) {
	static_cast<core::Loop *>(_context->getGlLoop())
			->compileResource(sp::move(res), sp::move(cb), preload);
}

void AppWindow::compileMaterials(Rc<core::MaterialInputData> &&req,
		const Vector<Rc<core::DependencyEvent>> &deps) {
	static_cast<core::Loop *>(_context->getGlLoop())->compileMaterials(sp::move(req), deps);
}

FrameCapture *AppWindow::getFrameCapture() {
	if (!_frameCapture) {
		_frameCapture = Rc<FrameCapture>::create(_application, this);
	}

	// Re-read, not latched: the surface answers only once a swapchain is configured.
	_frameCapture->setSurfaceSupported(_appSwapchainConfig.transferSrc);
	return _frameCapture;
}

bool AppWindow::scheduleOffscreenFrame(Function<void(bool)> &&cb) {
	if (!_presentationEngine) {
		return false;
	}

	_context->performOnThread([this, cb = sp::move(cb)]() mutable {
		_presentationEngine->scheduleOffscreenFrame(sp::move(cb));
	}, this);
	return true;
}

Rc<core::FrameCaptureInput> AppWindow::takeFrameCaptureInput() {
	// Not getFrameCapture(): runs every frame, and must not create a capture object.
	if (!_frameCapture || !_frameCapture->hasPending()) {
		return nullptr;
	}

	auto targets = _frameCapture->takePending();

	auto input = Rc<core::FrameCaptureInput>::alloc();
	input->regions.reserve(targets.size());
	for (auto &it : targets) {
		if (auto image = it->getImage()) {
			input->regions.emplace_back(
					core::FrameCaptureInput::Region{Rc<core::ImageObject>(image), it->getRegion()});
		}
	}

	if (input->regions.empty()) {
		// Nothing survived: report the batch so targets do not wait for a copy that will never
		// happen.
		_frameCapture->handleCaptured(targets, false);
		return nullptr;
	}

	// finalize() runs on the loop thread; everything the targets touch is app-thread state.
	input->completion = [this, targets = sp::move(targets), guard = Rc<AppWindow>(this)](
								bool success) mutable {
		_application->performOnAppThread(
				[this, targets = sp::move(targets), success, guard = sp::move(guard)] {
			if (_frameCapture) {
				_frameCapture->handleCaptured(targets, success);
			}
		}, this);
	};

	return input;
}

void AppWindow::compileImage(const Rc<core::DynamicImage> &img, Function<void(bool)> &&cb) {
	static_cast<core::Loop *>(_context->getGlLoop())->compileImage(img, sp::move(cb));
}

void AppWindow::updateImage(const Rc<core::DynamicImage> &img, BytesView data,
		Function<void(bool)> &&cb) {
	static_cast<core::Loop *>(_context->getGlLoop())->updateImage(img, data, sp::move(cb));
}

void AppWindow::updateImageStable(const Rc<core::DynamicImage> &img, BytesView data,
		Function<void(bool)> &&cb) {
	static_cast<core::Loop *>(_context->getGlLoop())->updateImageStable(img, data, sp::move(cb));
}

void AppWindow::attachRenderQueue(const Rc<core::Queue> &queue) {
	// Announce it to the client (the Director) so it can resolve this graph by name per frame.
	if (_client && queue) {
		_client->handleRenderQueueAttached(queue);
	}

	_context->performOnThread([this, queue] {
		runWithQueue(queue);
		setReadyForNextFrame();
	}, this, false);
}

void AppWindow::setPreferredFrameInterval(uint64_t value) { setPresentationFrameInterval(value); }

core::FrameTimingInfo AppWindow::getFrameTiming() const {
	core::FrameTimingInfo info;
	if (_presentationEngine) {
		info.lastFrameInterval = _presentationEngine->getLastFrameInterval();
		info.avgFrameInterval = _presentationEngine->getAvgFrameInterval();
		info.lastFrameTime = _presentationEngine->getLastFrameTime();
		info.lastFenceFrameTime = _presentationEngine->getLastFenceFrameTime();
		info.lastTimestampFrameTime = _presentationEngine->getLastTimestampFrameTime();
		info.lastFrameOrder = _presentationEngine->getLastFrameOrder();
	}
	return info;
}

bool AppWindow::enableState(WindowState state) {
	if (!validateStateChange(state, "enableState")) {
		return false;
	}

	_context->performOnThread([this, state]() { _window->enableState(state); }, this);
	return true;
}

bool AppWindow::disableState(WindowState state) {
	if (!validateStateChange(state, "disableState")) {
		return false;
	}

	_context->performOnThread([this, state]() {
		if (_window) {
			_window->disableState(state);
		}
	}, this);
	return true;
}

void AppWindow::acquireTextInput(TextInputRequest &&req) {
	_context->performOnThread([this, data = move(req)]() {
		if (_window) {
			_window->acquireTextInput(data);
		}
	}, this);
}

void AppWindow::setTextInputHints(uint64_t serial, const core::TextInputHints &hints) {
	_context->performOnThread([this, serial, hints] {
		if (_window) {
			_window->setTextInputHints(serial, hints);
		}
	}, this);
}

void AppWindow::releaseTextInput() {
	_context->performOnThread([this]() {
		if (_window) {
			_window->releaseTextInput();
		}
	}, this);
}

void AppWindow::performTextInput(TextInputCommand &&cmd) {
	_context->performOnThread([this, cmd = sp::move(cmd)]() {
		if (_window) {
			_window->performTextInput(cmd);
		}
	}, this);
}

void AppWindow::updateLayers(sprt::window::Vector<WindowLayer> &&layers) {
	_context->performOnThread([this, layers = sp::move(layers)]() mutable {
		if (_window) {
			_window->updateLayers(sp::move(layers));
		}
	}, this);
}

void AppWindow::acquireScreenInfo(Function<void(NotNull<ScreenInfo>)> &&cb, Ref *ref) {
	_context->performOnThread([this, cb = sp::move(cb), ref = Rc<Ref>(ref)]() mutable {
		auto winfo = _window->getInfo();
		if (hasFlag(winfo->capabilities, WindowCapabilities::DirectOutput)
				&& hasFlag(winfo->flags, WindowCreationFlags::DirectOutput)) {
			auto info = _presentationEngine->getScreenInfo();
			_application->performOnAppThread(
					[cb = sp::move(cb), ref = move(ref), info = move(info)]() mutable {
				cb(info);
				ref = nullptr;
				info = nullptr;
			}, this);
		} else {
			_application->acquireScreenInfo(sp::move(cb), ref);
		}
	}, this);
}

bool AppWindow::setFullscreen(FullscreenInfo &&info, Function<void(Status)> &&cb, Ref *ref) {
	if (!hasFlag(getCapabilities(), WindowCapabilities::Fullscreen)) {
		return false;
	}
	_context->performOnThread(
			[this, info = move(info), cb = sp::move(cb), ref = Rc<Ref>(ref)]() mutable {
		auto winfo = _window->getInfo();
		auto useDirect = hasFlag(winfo->capabilities, WindowCapabilities::DirectOutput)
				&& hasFlag(winfo->flags, WindowCreationFlags::DirectOutput);
		if (useDirect) {
			auto st = _presentationEngine->setFullscreenSurface(info.id, info.mode);
			_application->performOnAppThread([st, cb = sp::move(cb), ref = move(ref)]() mutable {
				cb(st);
				ref = nullptr;
			}, this);
		} else {
			_window->setFullscreen(move(info),
					[this, cb = sp::move(cb), ref = move(ref)](Status st) mutable {
				_application->performOnAppThread(
						[st, cb = sp::move(cb), ref = move(ref)]() mutable {
					cb(st);
					ref = nullptr;
				}, this);
			}, this);
		}
	}, this);
	return true;
}

void AppWindow::setWindowExtent(Extent2 extent, Function<void(Status)> &&cb, Ref *ref) {
	_context->performOnThread([this, extent, cb = sp::move(cb), ref = Rc<Ref>(ref)]() mutable {
		auto st = _window ? _window->setExtent(extent) : Status::ErrorInvalidArguemnt;
		_application->performOnAppThread([st, cb = sp::move(cb), ref = move(ref)]() mutable {
			if (cb) {
				cb(st);
			}
			ref = nullptr;
		}, this);
	}, this);
}

bool AppWindow::isDialogSupported(sprt::window::DialogType type) const {
	return _context->isDialogSupported(type);
}

Status AppWindow::openDialog(NotNull<sprt::window::DialogRequest> req) {
	if (!req->callback) {
		return Status::ErrorInvalidArguemnt;
	}

	// This window owns the dialog: it parents it, blocks for it, and takes it down with itself. A
	// virtual window has no OS window to parent anything, so its dialog opens as a windowless one
	// (Context::openDialog) and is not cancelled with the window.
	req->parentWindowId = isVirtual() ? String() : _windowId;
	_pendingDialogs.emplace_back(req);

	// Wrap the caller's callback so the pending list is pruned on the thread that owns it. The
	// completion is delivered on the app looper, which is this same thread.
	auto cb = sp::move(req->callback);
	req->callback = [this, self = Rc<AppWindow>(this), r = Rc<sprt::window::DialogRequest>(req),
							cb = sp::move(cb)](const sprt::window::DialogResult &res) mutable {
		for (auto it = _pendingDialogs.begin(); it != _pendingDialogs.end(); ++it) {
			if (*it == r) {
				_pendingDialogs.erase(it);
				break;
			}
		}
		cb(res);
	};

	_context->performOnThread([this, req = Rc<sprt::window::DialogRequest>(req)]() mutable {
		auto looper = _application->getLooper();
		if (!looper) {
			return; // app thread already gone; nothing can deliver a completion any more
		}
		// A closing window needs no special case: openDialog declines with ErrorCancelled if the
		// parent is already gone, or performWindowTeardown cancels the dialog; both answer the
		// callback.
		_context->openDialog(looper, sp::move(req));
	}, this);
	return Status::Ok;
}

Status AppWindow::cancelDialog(NotNull<sprt::window::DialogRequest> req) {
	_context->performOnThread([this, req = Rc<sprt::window::DialogRequest>(req)]() mutable {
		_context->cancelDialog(req);
	}, this);
	return Status::Ok;
}

bool AppWindow::setPreferredFrameRate(float value, Function<void(Status)> &&cb) {
	_context->performOnThread([this, cb = sp::move(cb), value]() mutable {
		auto st = _window->setPreferredFrameRate(value);
		_application->performOnAppThread([st, cb = sp::move(cb)]() mutable { cb(st); }, this);
	}, this);
	return true;
}

void AppWindow::captureScreenshot(
		Function<void(const core::ImageInfoData &info, BytesView view)> &&cb) {
	_context->performOnThread([this, cb = sp::move(cb)]() mutable {
		/* The engine may be gone by the time this runs: `end()` clears `_presentationEngine` on the
		context thread, so a window closed during a capture leaves a null. Answer empty rather than
		dropping the callback; callers handle an empty capture as a failure. */
		if (!_presentationEngine) {
			if (cb) {
				cb(core::ImageInfoData(), BytesView());
			}
			return;
		}
		_presentationEngine->captureScreenshot(sp::move(cb));
	}, this);
}

bool AppWindow::openWindowMenu(Vec2 pos) {
	if (hasFlag(_state, WindowState::AllowedWindowMenu)) {
		_context->performOnThread([this, pos]() { _window->openWindowMenu(pos); }, this);
		return true;
	}
	return false;
}

void AppWindow::handleBackButton() {
	if (_window) {
		_context->performOnThread([this]() { _window->handleBackButton(); }, this);
	}
}

void AppWindow::handleContextStateUpdate(WindowState state) {
	static constexpr auto FullscreenExclusiveMask =
			WindowState::Fullscreen | WindowState::Focused | WindowState::Enabled;
	if (_contextState != state) {
		auto changes = state ^ _contextState;
		_contextState = state;
		if (hasFlag(changes, FullscreenExclusiveMask)
				&& hasFlagAll(_contextState, FullscreenExclusiveMask)) {
			_presentationEngine->enableExclusiveFullscreen();
		}
	}
}

void AppWindow::synchronizeClose() {
	if (_syncClose) {
		_context->getLooper()->wakeup();
	}
}

} // namespace stappler::xenolith
