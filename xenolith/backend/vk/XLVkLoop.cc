/**
 Copyright (c) 2022 Roman Katuntsev <sbkarr@stappler.org>
 Copyright (c) 2023-2025 Stappler LLC <admin@stappler.dev>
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

#include "XLVkLoop.h"
#include "XLVkInstance.h"
#include "XLVkDevice.h"
#include "XLVkTextureSet.h"
#include "XLCoreFrameCache.h"

#include "XLVkTransferQueue.h"
#include "XLVkRenderQueueCompiler.h"
#include "XLVkMeshCompiler.h"
#include "XLVkMaterialCompiler.h"
#include "XLVkPresentationEngine.h"
#include "XLVkHeadlessPresentation.h"

#include <sprt/runtime/dispatch/looper.h>
#include <sprt/runtime/dispatch/handle.h>

#include <stdio.h>
#include <stdlib.h>

#define XL_VK_DEPS_DEBUG 0
#define XL_VK_PAUSE_TIMER 1

namespace STAPPLER_VERSIONIZED stappler::xenolith::vk {

struct DependencyRequest : public Ref {
	Vector<Rc<core::DependencyEvent>> events;
	Function<void(bool)> callback;
	uint64_t initial = 0;
	uint32_t signaled = 0;
	bool success = true;
};

struct Loop::Internal final : memory::AllocPool {
	Internal(memory::pool_t *pool, Loop *l)
	: pool(pool), loop(l), instance(static_cast<Instance *>(l->getInstance())) { }

	void setDevice(Rc<Device> &&dev) {
		device = move(dev);
		loop->publishFormatFeatures(device->getFormatFeatures());

		transferQueue = Rc<TransferQueue>::create();
		materialQueue = Rc<MaterialCompiler>::create();

		renderQueueCompiler =
				Rc<RenderQueueCompiler>::create(*device, transferQueue, materialQueue);

		compileQueue(transferQueue, [this](bool success) {
			if (!success) {
				return;
			}

			loop->performOnThread([this] {
				if (!_running.load()) {
					return;
				}
				mem_pool::perform([&] {
					for (auto &it : _tmpResources) {
						auto h = loop->makeFrame(transferQueue->makeRequest(sp::move(it)), 0);
						h->update(true);
					}
					_tmpResources.clear();
				}, pool);
			}, loop, true);
		});
		compileQueue(materialQueue, [this](bool success) {
			if (!success) {
				return;
			}

			loop->performOnThread([this] {
				if (!_running.load()) {
					return;
				}

				mem_pool::perform([&] {
					for (auto &req : _tmpMaterials) {
						if (materialQueue->inProgress(req.first->attachment)) {
							materialQueue->appendRequest(req.first->attachment, sp::move(req.first),
									sp::move(req.second));
						} else {
							auto attachment = req.first->attachment;
							materialQueue->setInProgress(attachment);
							materialQueue->runMaterialCompilationFrame(*loop, sp::move(req.first),
									sp::move(req.second));
						}
					}
					_tmpMaterials.clear();
				}, pool);
			}, loop, true);
		});
	}

	void endDevice() {
		if (!device) {
			return;
		}

		defaultFences.clear();
		swapchainFences.clear();
		device->end();
		device = nullptr;
		instance = nullptr;
	}

	void update(bool lockfree = true) {
		auto it = scheduledFences.begin();
		while (it != scheduledFences.end()) {
			if ((*it)->check(*loop, lockfree)) {
				it = scheduledFences.erase(it);
			} else {
				++it;
			}
		}

#if XL_VK_PAUSE_TIMER
		if (updateTimerHandle && scheduledFences.empty()) {
			updateTimerHandle->pause();
		}
#endif
	}

	void waitIdle() {
		// wait for all pending tasks on fences
		for (auto &it : scheduledFences) { it->check(*loop, false); }
		scheduledFences.clear();

		if (device) {
			// wait for device
			device->waitIdle();
		}

		// An exported fence is never waited on: after export its own status may stay unsignaled. The
		// device is idle now, so whatever it was waiting for has finished.
		auto exported = sp::move(exportedFences);
		exportedFences.clear();
		for (auto &it : exported) {
			it.second.fence->checkExternal(*loop, true);
			if (it.second.handle) {
				it.second.handle->cancel();
			}
		}
	}

	// Releases the exported fences that finished without their fd firing, or on a lost device.
	void watchExported() {
		auto lost = device && device->isDeviceLost();
		auto it = exportedFences.begin();
		while (it != exportedFences.end()) {
			if (it->second.fence->checkExternal(*loop, lost)) {
				if (it->second.handle) {
					it->second.handle->cancel();
				}
				it = exportedFences.erase(it);
			} else {
				++it;
			}
		}
		if (exportedFences.empty() && exportWatchHandle) {
			exportWatchHandle->pause();
		}
	}

	void forgetExported(Fence *fence) {
		auto it = exportedFences.find(fence);
		if (it != exportedFences.end()) {
			// Called from the handle's own completion: its reference is dropped later, not inside it.
			loop->performOnThread([entry = sp::move(it->second)]() { }, nullptr, false);
			exportedFences.erase(it);
		}
	}

	void startExportWatch() {
		if (!exportWatchHandle) {
			exportWatchHandle = loop->getLooper()->scheduleTimer(sprt::dispatch::TimerInfo{
				.completion = sprt::dispatch::TimerInfo::Completion::create<Loop>(loop,
						[](Loop *loop, sprt::dispatch::TimerHandle *, uint32_t, Status) {
				if (loop->_internal) {
					loop->_internal->watchExported();
				}
			}),
				.interval = TimeInterval::microseconds(config::ExportedFenceWatchInterval),
				.count = sprt::dispatch::TimerInfo::Infinite});
		} else {
			// A running watch answers ErrorNoSuchProcess, which is fine.
			exportWatchHandle->resume();
		}
	}

	void compileResource(Rc<TransferResource> &&req) {
		loop->performOnThread([this, req = move(req)]() mutable {
			if (!_running.load()) {
				return;
			}

			if (!transferQueue->isCompiled()) {
				mem_pool::perform([&] { _tmpResources.emplace_back(move(req)); }, pool);
			} else {
				auto h = loop->makeFrame(transferQueue->makeRequest(sp::move(req)), 0);
				h->update(true);
			}
		}, loop, true);
	}

	void compileQueue(const Rc<core::Queue> &req, Function<void(bool)> &&cb = nullptr) {
		if (!_running.load()) {
			return;
		}

		if (!device) {
			log::source().error("vk::Loop", "No device to compileQueue");
			if (cb) {
				cb(false);
			}
			return;
		}

		if (device->isDeviceLost()) {
			if (cb) {
				cb(false);
			}
			return;
		}

		auto input = Rc<RenderQueueInput>::alloc();
		input->queue = req;

		auto h = Rc<DeviceFrameHandle>::create(*loop, *device,
				renderQueueCompiler->makeRequest(move(input)), 0);
		h->setCompleteCallback([compiler = renderQueueCompiler, dev = device, cb = sp::move(cb),
									   req = Rc<core::Queue>(req)](FrameHandle &handle) {
			auto success =
					compiler->completeQueue(*handle.getLoop(), *dev, *req, handle.isValid());
			if (cb) {
				cb(success);
			}
		});

		h->update(true);
	}

	void compileMaterials(Rc<core::MaterialInputData> &&req, Vector<Rc<DependencyEvent>> &&deps) {
		loop->performOnThread([this, req = move(req), deps = sp::move(deps)]() mutable {
			if (!_running.load()) {
				return;
			}
			mem_pool::perform([&] {
				if (!materialQueue->isCompiled()) {
					_tmpMaterials.emplace_back(move(req),
							mem_pool::Vector<Rc<DependencyEvent>>(deps.begin(), deps.end()));
				} else {
					if (materialQueue->inProgress(req->attachment)) {
						materialQueue->appendRequest(req->attachment, sp::move(req),
								sp::move(deps));
					} else {
						auto attachment = req->attachment;
						materialQueue->setInProgress(attachment);
						materialQueue->runMaterialCompilationFrame(*loop, sp::move(req),
								sp::move(deps));
					}
				}
			}, pool);
		}, loop, true);
	}

	void signalDependencies(const Vector<Rc<DependencyEvent>> &events, Queue *queue, bool success) {
		for (auto &it : events) {
			if (!it->signal(queue, success)) {
				continue;
			}

			auto iit = dependencyRequests.find(it.get());
			if (iit == dependencyRequests.end()) {
				// Nothing waits on this event
				continue;
			}

			// Detach the waiter list and drop the map entry before running any callback: a
			// callback starts the next frame, which re-enters waitForDependencies (and through it
			// signalDependencies) and mutates this very map. Iterating it across a callback — and
			// erasing with an iterator taken before one — walks freed nodes.
			Vector<Rc<DependencyRequest>> waiters;
			mem_pool::perform([&] {
				waiters = sp::move(iit->second);
				dependencyRequests.erase(iit);
			}, pool);

			for (auto &v : waiters) {
				if (!success) {
					v->success = false;
				}
				++v->signaled;
				if (v->signaled == v->events.size()) {
#if XL_VK_DEPS_DEBUG
					StringStream str;
					str << "signalDependencies:";
					for (auto &e : v->events) { str << " " << e->getId(); }
					log::source().debug("vk::Loop", "Signal: ", str.str());
#endif
					v->callback(v->success);
				}
			}
		}
	}

	void waitForDependencies(Vector<Rc<DependencyEvent>> &&events, Function<void(bool)> &&cb) {
		if (!_running) {
			cb(false);
			return;
		}
		mem_pool::perform([&] {
#if XL_VK_DEPS_DEBUG
			StringStream str;
			str << "waitForDependencies:";
			for (auto &it : events) { str << " " << it->getId(); }
			log::source().debug("vk::Loop", "Wait: ", str.str());
#endif

			auto req = Rc<DependencyRequest>::alloc();
			req->events = sp::move(events);
			req->callback = sp::move(cb);
			req->initial = sp::platform::clock(ClockType::Monotonic);

			mem_pool::perform([&] {
				for (auto &it : req->events) {
					if (it->isSignaled()) {
						if (!it->isSuccessful()) {
							req->success = false;
						}
						++req->signaled;
					} else {
						auto rIt = dependencyRequests.find(it.get());
						if (rIt == dependencyRequests.end()) {
							dependencyRequests.emplace(it.get(), Vector{req});
						} else {
							rIt->second.emplace_back(req);
						}
					}
				}
			}, pool);

			if (req->signaled == req->events.size()) {
#if XL_VK_DEPS_DEBUG
				log::source().debug("vk::Loop", "Run: ", str.str());
#endif
				req->callback(req->success);
			}
		}, pool);
	}

	void scheduleFence(Rc<Fence> &&fence) {
		if (!_running) {
			fence->check(*loop, false);
			return;
		}

		auto raw = fence.get();
		if (auto handle = fence->exportFence(*loop, [this, raw] { forgetExported(raw); })) {
			mem_pool::perform([&] {
				exportedFences.emplace(raw, ExportedFence{sp::move(fence), sp::move(handle)});
			}, pool);
			startExportWatch();
		} else {
			if (scheduledFences.empty()) {
#if XL_VK_PAUSE_TIMER
				auto status = updateTimerHandle->resume();
				if (status != Status::Ok) {
					log::source().error("vk::Loop", "Fail to resume fence scheduler: ", status);
				}
#endif
			}
			mem_pool::perform([&] { scheduledFences.emplace(move(fence)); }, pool);
		}
	}

	memory::allocator_t *alloc = nullptr;
	memory::pool_t *pool = nullptr;

	Loop *loop = nullptr;
	Rc<core::LoopInfo> info;

	Rc<sprt::dispatch::TimerHandle> updateTimerHandle;
	Rc<sprt::dispatch::TimerHandle> exportWatchHandle;

	Map<DependencyEvent *, Vector<Rc<DependencyRequest>>> dependencyRequests;

	sprt::mutex resourceMutex;

	Rc<Instance> instance;
	Rc<Device> device;
	mem_pool::Vector<Rc<Fence>> defaultFences;
	mem_pool::Vector<Rc<Fence>> swapchainFences;
	// Every frame adds and erases fences here: the pool would keep each small node.
	Set<Rc<Fence>> scheduledFences;

	struct ExportedFence {
		Rc<Fence> fence;
		Rc<sprt::dispatch::PollHandle> handle;
	};

	Map<Fence *, ExportedFence> exportedFences;

	Rc<RenderQueueCompiler> renderQueueCompiler;
	Rc<TransferQueue> transferQueue;
	Rc<MaterialCompiler> materialQueue;
	Rc<MeshCompiler> meshQueue;

	sprt::atomic<bool> _running = true;

	mem_pool::Vector<Rc<TransferResource>> _tmpResources;
	mem_pool::Vector<Pair<Rc<core::MaterialInputData>, mem_pool::Vector<Rc<DependencyEvent>>>>
			_tmpMaterials;
};

Loop::~Loop() {
	if (::getenv("XL_WM_MEMORY_DIAG")) {
		::printf("TAU-VK loop=%p destroy\n", static_cast<void *>(this));
		::fflush(stdout);
	}
	_looper->performOnThread([internal = _internal, frameCache = _frameCache] {
		internal->_running = false;

		if (frameCache) {
			frameCache->invalidate();
		}

		internal->waitIdle();
		internal->endDevice();

		auto memalloc = internal->alloc;
		auto mempool = internal->pool;

		delete internal;

		if (frameCache) {
			frameCache->invalidate();
		}

		memory::pool::destroy(mempool);
		memory::allocator::destroy(memalloc);
	}, nullptr);
}

bool Loop::init(NotNull<sprt::dispatch::Looper> looper, NotNull<core::Instance> instance,
		Rc<LoopInfo> &&info) {
	if (!core::Loop::init(looper, instance, move(info))) {
		return false;
	}

	looper->performOnThread([&] {
		auto alloc = memory::allocator::create();
		auto pool = memory::pool::create(alloc);

		mem_pool::perform([&] {
			_internal = new (pool) vk::Loop::Internal(pool, this);
			_internal->alloc = alloc;
			_internal->pool = pool;
			_internal->info = _info;

			if (auto dev = _instance.get_cast<Instance>()->makeDevice(*_info)) {
				_internal->setDevice(move(dev));
				_frameCache = Rc<FrameCache>::create(*this, *_internal->device);
			} else if (_info->deviceIdx != core::InstanceDefaultDevice) {
				log::source().warn("vk::Loop",
						"Unable to create device with index: ", _info->deviceIdx,
						", fallback to default");
				_info->deviceIdx = core::InstanceDefaultDevice;
				if (auto dev = _instance.get_cast<Instance>()->makeDevice(*_info)) {
					_internal->setDevice(move(dev));
					_frameCache = Rc<FrameCache>::create(*this, *_internal->device);
				} else {
					log::source().error("vk::Loop", "Unable to create device");
					return;
				}
			} else {
				log::source().error("vk::Loop", "Unable to create device");
				return;
			}
		}, pool);
	}, this, true);

	return true;
}

void Loop::run() {
	_looper->performOnThread([&] {
		_internal->updateTimerHandle = _looper->scheduleTimer(sprt::dispatch::TimerInfo{
			.completion = sprt::dispatch::TimerInfo::Completion::create<Loop>(this,
					[](Loop *loop, sprt::dispatch::TimerHandle *, uint32_t valuu, Status status) {
			if (loop->_internal) {
				loop->_internal->update();
			}
			if (loop->_frameCache) {
				loop->_frameCache->clear();
			}
		}),
			.interval = TimeInterval::microseconds(config::PresentationSchedulerInterval),
			.count = sprt::dispatch::TimerInfo::Infinite});
		_internal->updateTimerHandle->setUserdata(this);
	}, this, true);
}

void Loop::stop() {
	_looper->performOnThread([&] {
		mem_pool::perform([&] {
			_internal->_running = false;
			const auto cancelledLocks = cancelPlaneFrameLocks();
			_internal->waitIdle();

			_internal->update(false);

			// A dependency can outlive its producer on a stopped loop.
			auto dependencies = sp::move(_internal->dependencyRequests);
			_internal->dependencyRequests.clear();
			for (auto &entry : dependencies) {
				for (auto &request : entry.second) {
					if (auto callback = sp::move(request->callback)) { callback(false); }
				}
			}

			// A queue goes back to the device through a task on this loop, which no longer runs: a
			// pass still waiting for one would keep its frame, the frame's output engine and window,
			// and this loop.
			if (_internal->device) {
				_internal->device->invalidateQueueWaiters();
			}

			_internal->updateTimerHandle->cancel();
			_internal->updateTimerHandle->setUserdata(nullptr);
			_internal->updateTimerHandle = nullptr;

			if (_internal->exportWatchHandle) {
				_internal->exportWatchHandle->cancel();
				_internal->exportWatchHandle = nullptr;
			}

			_internal->transferQueue = nullptr;
			_internal->renderQueueCompiler = nullptr;
			_internal->materialQueue = nullptr;
			_internal->meshQueue = nullptr;

			_internal->defaultFences.clear();
			_internal->swapchainFences.clear();
			_internal->_tmpResources.clear();
			_internal->_tmpMaterials.clear();

			// Cached swapchain views retain the loop through their release callbacks.
			// Drop them while stopping so they cannot keep the loop's destructor from running.
			if (_frameCache) {
				_frameCache->invalidate();
			}
			if (::getenv("XL_WM_MEMORY_DIAG")) {
				::printf("TAU-VK loop=%p stopped refs=%u device=%p device_refs=%u instance=%p cancelled_locks=%zu\n",
						static_cast<void *>(this), getReferenceCount(),
						static_cast<void *>(_internal->device.get()),
						_internal->device ? _internal->device->getReferenceCount() : 0,
						static_cast<void *>(_internal->instance.get()), cancelledLocks);
				::fflush(stdout);
			}

#if SPRT_REF_DEBUG
			if (_internal->loop->getReferenceCount() > 1) {
				_internal->loop->foreachBacktrace(
						[](uint64_t id, time_t t, const sprt::__pool_list<StringView> &list) {
					sprt::cout << "(Loop) Ref:" << id << "\n";
					for (auto &it : list) {
						sprt::cout << "\t" << it << "\n"; //
					}
				});
			}
#endif
		}, _internal->pool);
	}, this);
}

bool Loop::isRunning() const { return _internal && _internal->_running; }

void Loop::compileResource(Rc<core::Resource> &&req, Function<void(bool)> &&cb,
		bool preload) const {
	auto res = Rc<TransferResource>::create(_internal->device->getAllocator(), sp::move(req),
			sp::move(cb));
	if (preload) {
		res->initialize();
	}
	performOnThread([this, res = sp::move(res)]() mutable {
		if (!_internal) {
			return;
		}
		_internal->compileResource(sp::move(res));
	}, const_cast<Loop *>(this), true);
}

void Loop::compileQueue(const Rc<Queue> &req, Function<void(bool)> &&callback) const {
	performOnThread([this, req, callback = sp::move(callback)]() mutable {
		if (!_internal) {
			return;
		}
		_internal->compileQueue(req, sp::move(callback));
	}, const_cast<Loop *>(this), true);
}

void Loop::compileMaterials(Rc<core::MaterialInputData> &&req,
		const Vector<Rc<DependencyEvent>> &deps) const {
	performOnThread([this, req = move(req), deps = deps]() mutable {
		if (!_internal) {
			return;
		}
		_internal->compileMaterials(sp::move(req), sp::move(deps));
	}, const_cast<Loop *>(this), true);
}

void Loop::compileImage(const Rc<core::DynamicImage> &img, Function<void(bool)> &&callback) const {
	performOnThread([this, img, callback = sp::move(callback)]() mutable {
		if (!_internal) {
			if (callback) { callback(false); }
			return;
		}
		if (!_internal->device) {
			slog().error("vk::Loop", "No device loaded");
			if (callback) {
				callback(false);
			}
			return;
		}
		if (_internal->device->isDeviceLost()) {
			if (callback) {
				callback(false);
			}
			return;
		}
		_internal->device->compileImage(*this, img, sp::move(callback));
	}, const_cast<Loop *>(this), true);
}

void Loop::updateImage(const Rc<core::DynamicImage> &img, BytesView data,
		Function<void(bool)> &&callback) const {
	// Copy at call time: the task runs on the loop thread, and updateImage does not ask the caller
	// to keep its staging buffer alive past the call (updateImageStable is the one that does).
	Bytes copy(data.size());
	if (!data.empty()) {
		sprt::memcpy(copy.data(), data.data(), data.size());
	}

	performOnThread([this, img, copy = sp::move(copy), callback = sp::move(callback)]() mutable {
		if (!_internal || !_internal->device) {
			if (_internal) {
				slog().error("vk::Loop", "No device loaded");
			}
			if (callback) {
				callback(false);
			}
			return;
		}
		_internal->device->updateImage(*this, img, sp::move(copy), sp::move(callback));
	}, const_cast<Loop *>(this), true);
}

void Loop::transferPlaneImage(const Rc<core::DynamicImage> &image, BytesView pixels,
		Function<void(bool)> &&callback, bool stageForComposition) const {
	Bytes copy(pixels.size());
	if (!pixels.empty()) {
		sprt::memcpy(copy.data(), pixels.data(), pixels.size());
	}
	performOnThread([this, image, copy = sp::move(copy), callback = sp::move(callback),
			stageForComposition]() mutable {
		auto device = getDevice();
		if (!device || device->isDeviceLost()) {
			callback(false);
			return;
		}
		const bool update = !copy.empty();
		device->doImageTransfer(*this, image, sp::move(copy), update, sp::move(callback), true,
				stageForComposition);
	}, const_cast<Loop *>(this), true);
}

void Loop::runRenderQueue(Rc<FrameRequest> &&req, uint64_t gen, Function<void(bool)> &&callback) {
	performOnThread([this, req = sp::move(req), gen, callback = sp::move(callback)]() mutable {
		if (!_internal || !_internal->_running.load()) {
			return;
		}

		auto frame = makeFrame(move(req), gen);
		if (!frame) {
			if (callback) {
				callback(false);
			}
			return;
		}
		if (callback) {
			frame->setCompleteCallback([this, callback = sp::move(callback)](FrameHandle &handle) {
				if (!_internal || !_internal->_running.load()) {
					return;
				}
				callback(handle.isValid());
			});
		}
		// On a lost device the frame is refused before it records anything; invalidation still
		// finalizes the request and signals its dependencies.
		if (_internal->device->isDeviceLost()) {
			frame->invalidate();
		} else {
			frame->update(true);
		}
	}, this, true);
}

void Loop::performInQueue(Rc<sprt::dispatch::Task> &&task) const {
	if (_internal && _internal->_running.load()) {
		const auto status = _looper->performAsync(move(task));
		if (isSuccessful(status) || status == Status::Declined || !task) {
			return;
		}
	}

	// A rejected submission still owns resources until its dispatcher completion runs.
	_looper->performOnThread([task = move(task)] { task->cancel(); }, nullptr, false);
}

void Loop::performInQueue(Function<void()> &&func, Ref *target) const {
	if (!_internal || !_internal->_running.load()) {
		return;
	}

	_looper->performAsync(sp::move(func), target);
}

void Loop::performOnThread(Function<void()> &&func, Ref *target, bool immediate,
		StringView tag) const {
	if (!_internal || !_internal->_running.load()) {
		return;
	}

	if (immediate) {
		if (_looper->isOnThisThread()) {
			func();
			return;
		}
	}

	_looper->performOnThread(sp::move(func), target, immediate, tag);
}

auto Loop::makeFrame(Rc<FrameRequest> &&req, uint64_t gen) -> Rc<FrameHandle> {
	if (!_internal->device) {
		return nullptr;
	}
	return Rc<DeviceFrameHandle>::create(*this, *_internal->device, move(req), gen);
}

Rc<core::Framebuffer> Loop::acquireFramebuffer(const PassData *data,
		SpanView<Rc<core::ImageView>> views) {
	return _frameCache->acquireFramebuffer(data, views);
}

void Loop::releaseFramebuffer(Rc<core::Framebuffer> &&fb) {
#if SPRT_TAU
	// Idle PowerVR framebuffers hold firmware render targets.
	if (_internal->device->getInfo().properties.deviceDriver.driverID
			== VK_DRIVER_ID_IMAGINATION_OPEN_SOURCE_MESA) {
		return;
	}
#endif
	_frameCache->releaseFramebuffer(move(fb));
}

auto Loop::acquireImage(const ImageAttachment *a, const AttachmentHandle *h,
		const core::ImageInfoData &i) -> Rc<ImageStorage> {
	core::ImageInfoData info(i);
	// Vulkan allows transient storage only for attachment-only usage (VUID-00963).
	constexpr auto attachments = core::ImageUsage::ColorAttachment
			| core::ImageUsage::DepthStencilAttachment | core::ImageUsage::InputAttachment;
	if (a->isTransient() && (info.usage & attachments) != core::ImageUsage::None
			&& (info.usage & ~attachments) == core::ImageUsage::None) {
		info.usage |= core::ImageUsage::TransientAttachment;
	}

	auto views = a->getImageViews(info);
	return _frameCache->acquireImage(a->getId(), info, views);
}

void Loop::releaseImage(Rc<ImageStorage> &&image) {
	performOnThread([this, image = move(image)]() mutable {
		_frameCache->releaseImage(move(image));
	}, this, true);
}

Rc<core::Semaphore> Loop::makeSemaphore() { return _internal->device->makeSemaphore(); }

core::ImageFormat Loop::getCommonFormat() const { return _info->defaultFormat; }

SpanView<core::ImageFormat> Loop::getSupportedDepthStencilFormat() const {
	return _internal->device->getSupportedDepthStencilFormat();
}

core::ImageFormatSupport Loop::getImageFormatSupport(core::ImageFormat format,
		core::ImageUsage usage) const {
	if (!_formatFeaturesReady.load()) {
		return core::ImageFormatSupport::Unknown;
	}
	return vk::getImageFormatSupport(
			SpanView<VkFormatFeatureFlags>(_formatFeatures, FormatFeatureCount), format, usage);
}

void Loop::publishFormatFeatures(SpanView<VkFormatFeatureFlags> features) {
	if (_formatFeaturesReady.load() || features.size() != FormatFeatureCount) {
		return;
	}
	for (uint32_t i = 0; i < FormatFeatureCount; ++i) { _formatFeatures[i] = features[i]; }
	_formatFeaturesReady.store(true);
}

Rc<core::Fence> Loop::acquireFence(core::FenceType type) {
	auto initFence = [&](const Rc<Fence> &fence) {
		// The fence owns these callbacks. Retain it only while running or posting their work.
		auto fencePtr = fence.get();
		fence->setFrame([guard = Rc<Loop>(this), fencePtr] {
			auto pending = Rc<Fence>(fencePtr);
			if (guard->_looper->isOnThisThread()) {
				guard->_internal->scheduleFence(move(pending));
			} else {
				// Use the dispatcher so a stopped loop still resolves the fence callbacks.
				guard->_looper->performOnThread([guard, pending = move(pending)]() mutable {
					if (!pending->check(*guard, true)) {
						guard->_internal->scheduleFence(move(pending));
					}
				}, guard, true);
			}
			return true;
		}, [guard = Rc<Loop>(this), fencePtr] {
			auto reusable = Rc<Fence>(fencePtr);
			reusable->clear();
			if (!guard->isRunning()) {
				return;
			}
			sprt::unique_lock<sprt::mutex> lock(guard->_internal->resourceMutex);
			switch (reusable->getType()) {
			case core::FenceType::Default:
				guard->_internal->defaultFences.emplace_back(move(reusable));
				break;
			case core::FenceType::Swapchain:
				guard->_internal->swapchainFences.emplace_back(move(reusable));
				break;
			}
		}, 0);
	};

	sprt::unique_lock<sprt::mutex > lock(_internal->resourceMutex);
	switch (type) {
	case core::FenceType::Default:
		if (!_internal->defaultFences.empty()) {
			auto ref = move(_internal->defaultFences.back());
			_internal->defaultFences.pop_back();
			initFence(ref);
			return ref;
		}
		break;
	case core::FenceType::Swapchain:
		if (!_internal->swapchainFences.empty()) {
			auto ref = move(_internal->swapchainFences.back());
			_internal->swapchainFences.pop_back();
			initFence(ref);
			return ref;
		}
		break;
	}
	lock.unlock();
	auto ref = Rc<Fence>::create(*_internal->device, type);
	initFence(ref);
	return ref;
}

void Loop::signalDependencies(const Vector<Rc<DependencyEvent>> &events, Queue *q, bool success) {
	if (!events.empty()) {
		if (_looper->isOnThisThread() && _internal) {
			_internal->signalDependencies(events, q, success);
			return;
		}

		performOnThread([this, events, success, q = Rc<Queue>(q)]() {
			_internal->signalDependencies(events, q, success);
		}, this, false);
	}
}

void Loop::waitForDependencies(const Vector<Rc<DependencyEvent>> &events,
		Function<void(bool)> &&cb) {
	if (events.empty()) {
		cb(true);
	} else {
		_looper->performOnThread([this, events = events, cb = sp::move(cb)]() mutable {
			if (_internal) {
				_internal->waitForDependencies(sp::move(events), sp::move(cb));
			} else {
				cb(false);
			}
		}, this, true);
	}
}

void Loop::waitIdle() {
	if (_internal) {
		_internal->waitIdle();
	}
}

void Loop::captureImage(Function<void(const ImageInfoData &info, BytesView view)> &&cb,
		const Rc<core::ImageObject> &image, core::AttachmentLayout l) {
	captureImage(sp::move(cb), image, l, 0);
}

void Loop::captureImage(Function<void(const ImageInfoData &info, BytesView view)> &&cb,
		const Rc<core::ImageObject> &image, core::AttachmentLayout l, uint32_t level) {
	performOnThread([this, cb = sp::move(cb), image, l, level]() mutable {
		if (!_internal->device || _internal->device->isDeviceLost()) {
			cb(image->getInfo(), BytesView());
			return;
		}
		_internal->device->readImage(*this, image.cast<Image>(), l, level, sp::move(cb));
	}, this, true);
}

void Loop::captureBuffer(Function<void(const BufferInfo &info, BytesView view)> &&cb,
		const Rc<core::BufferObject> &buf) {
	if ((buf->getInfo().usage & core::BufferUsage::TransferSrc) != core::BufferUsage::TransferSrc) {
		log::source().error("vk::Loop::captureBuffer", "Buffer '", buf->getName(),
				"' has no BufferUsage::TransferSrc flag to being captured");
		cb(buf->getInfo(), BytesView());
		return;
	}

	performOnThread([this, cb = sp::move(cb), buf]() mutable {
		if (!_internal->device || _internal->device->isDeviceLost()) {
			cb(buf->getInfo(), BytesView());
			return;
		}
		_internal->device->readBuffer(*this, buf.cast<Buffer>(), sp::move(cb));
	}, this, true);
}

Rc<core::PresentationEngine> Loop::makePresentationEngine(NotNull<core::PresentationWindow> w,
		core::PresentationOptions opts) {
	if (_internal->device) {
		if (opts.headless) {
			return Rc<HeadlessPresentationEngine>::create(this, _internal->device.get(), w, opts);
		}
		return Rc<PresentationEngine>::create(this, _internal->device.get(), w, opts);
	}
	return nullptr;
}

Device *Loop::getDevice() const { return _internal ? _internal->device.get() : nullptr; }

core::ImageFormatSupport getImageFormatSupport(SpanView<VkFormatFeatureFlags> table,
		core::ImageFormat format, core::ImageUsage usage) {
	auto index = uint32_t(format);
	if (index == 0 || index >= table.size()) {
		return core::ImageFormatSupport::Unknown;
	}

	auto features = table[index];
	if (features == 0) {
		return core::ImageFormatSupport::Unsupported;
	}

	VkFormatFeatureFlags required = 0;
	if (hasFlag(usage, core::ImageUsage::TransferSrc)) {
		required |= VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
	}
	if (hasFlag(usage, core::ImageUsage::TransferDst)) {
		required |= VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
	}
	if (hasFlag(usage, core::ImageUsage::Sampled)) {
		required |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	}
	if (hasFlag(usage, core::ImageUsage::Storage)) {
		required |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
	}
	if (hasFlag(usage, core::ImageUsage::ColorAttachment)) {
		required |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
	}
	if (hasFlag(usage, core::ImageUsage::DepthStencilAttachment)) {
		required |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
	}

	return (features & required) == required ? core::ImageFormatSupport::Supported
											 : core::ImageFormatSupport::Unsupported;
}

void Loop::performInit() { }

void Loop::finalizeInit() { }

} // namespace stappler::xenolith::vk
