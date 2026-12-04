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

#include "XLSoftLoop.h"
#include "XLSoftObject.h"
#include "XLSoftPipeline.h"
#include "XLSoftTextureSet.h"
#include "XLSoftQueuePass.h"
#include "XLSoftPresentation.h"
#include "XLSoftHeadlessPresentation.h"

#include "XLCoreFrameHandle.h"
#include "XLCoreFrameRequest.h"
#include "XLCoreResource.h"
#include "XLCoreDynamicImage.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::soft {

bool Loop::init(NotNull<sprt::dispatch::Looper> looper, NotNull<core::Instance> instance,
		Rc<LoopInfo> &&info) {
	if (!core::Loop::init(looper, instance, move(info))) {
		return false;
	}

	if (auto data = _info->backend.get_cast<LoopBackendInfo>()) {
		_asyncRaster = data->asyncRaster;
	}

	// The rasterizer fans tiles out to this looper's pool and, unless it runs asynchronously, takes
	// part in the work itself. Without a pool it draws in place either way.
	_backendFeatures.threadCount =
			sprt::max(1U, uint32_t(looper->getWorkersCount()) + (_asyncRaster ? 0 : 1));

	looper->performOnThread([&] {
		if (auto dev = _instance.get_cast<Instance>()->makeDevice(*_info)) {
			_device = move(dev);
			_frameCache = Rc<FrameCache>::create(*this, *_device);
			_running = true;
		} else {
			log::source().error("soft::Loop", "Unable to create device");
		}
	}, this, true);

	return _device != nullptr;
}

void Loop::run() {
	_looper->performOnThread([&] {
		// There is no device to poll: the timer exists only to retire fences and to let the frame
		// cache drop what the last frames stopped using.
		_updateTimerHandle = _looper->scheduleTimer(sprt::dispatch::TimerInfo{
			.completion = sprt::dispatch::TimerInfo::Completion::create<Loop>(this,
					[](Loop *loop, sprt::dispatch::TimerHandle *, uint32_t, Status) {
			loop->updateFences();
			if (loop->_frameCache) {
				loop->_frameCache->clear();
			}
		}),
			.interval = TimeInterval::microseconds(config::PresentationSchedulerInterval),
			.count = sprt::dispatch::TimerInfo::Infinite,
		});
		_updateTimerHandle->setUserdata(this);
	}, this, true);
}

void Loop::scheduleFence(Rc<core::Fence> &&fence) {
	_looper->performOnThread([this, fence = sp::move(fence)]() mutable {
		_scheduledFences.emplace_back(sp::move(fence));
	}, this, true);
}

void Loop::updateFences() {
	// A fence release callback can schedule new fences (frame completion starts the next frame),
	// so iterate a local copy.
	auto fences = sp::move(_scheduledFences);
	_scheduledFences.clear();

	for (auto &it : fences) {
		if (!it->check(*this, true)) {
			_scheduledFences.emplace_back(sp::move(it));
		}
	}
}

void Loop::stop() {
	_looper->performOnThread([&] {
		_running = false;
		cancelPlaneFrameLocks();

		if (_device) {
			_device->waitIdle();
		}

		updateFences();
		if (!_scheduledFences.empty()) {
			for (auto &it : _scheduledFences) { it->check(*this, false); }
			_scheduledFences.clear();
		}

		if (_updateTimerHandle) {
			_updateTimerHandle->cancel();
			_updateTimerHandle = nullptr;
		}

		if (_frameCache) {
			_frameCache->invalidate();
		}

		if (_device) {
			_device->end();
			_device = nullptr;
		}
	}, this);
}

bool Loop::isRunning() const { return _running.load(); }

void Loop::compileResource(Rc<core::Resource> &&req, Function<void(bool)> &&cb, bool preload) const {
	// No transfer queue and no staging: "uploading" a resource is filling host memory.
	performOnThread([this, req = sp::move(req), cb = sp::move(cb)]() mutable {
		bool success = true;

		for (auto &it : req->getBuffers()) {
			if (!it->buffer) {
				if (auto buffer = Rc<Buffer>::create(*_device, *it)) {
					it->buffer = move(buffer);
				} else {
					log::source().error("soft::Loop", "Fail to create resource buffer: ", it->key);
					success = false;
				}
			}
		}

		for (auto &it : req->getImages()) {
			if (!it->image) {
				if (auto image = Rc<Image>::create(*_device, *it)) {
					it->image = move(image);
				} else {
					log::source().error("soft::Loop", "Fail to create resource image: ", it->key);
					success = false;
					continue;
				}
			}

			for (auto &view : it->views) {
				if (!view->view) {
					view->view = Rc<ImageView>::create(*_device, it->image,
							core::ImageViewInfo(*view));
				}
			}
		}

		req->setCompiled(success);

		if (cb) {
			cb(success);
		}
	}, const_cast<Loop *>(this), true);
}

void Loop::compileQueue(const Rc<Queue> &req, Function<void(bool)> &&cb) const {
	performOnThread([this, req, cb = sp::move(cb)]() mutable {
		bool success = true;

		if (!req->prepare(*_device)) {
			log::source().error("soft::Loop", "Fail to prepare queue: ", req->getName());
			if (cb) {
				cb(false);
			}
			return;
		}

		for (auto &it : req->getPrograms()) {
			if (auto shader = Rc<Shader>::create(*_device, *it)) {
				it->program = _device->addProgram(shader);
			} else {
				log::source().error("soft::Loop", "Fail to compile program: ", it->key);
				success = false;
			}
		}

		if (auto res = req->getInternalResource()) {
			for (auto &it : res->getBuffers()) {
				if (!it->buffer) {
					if (auto buffer = Rc<Buffer>::create(*_device, *it)) {
						it->buffer = move(buffer);
					} else {
						log::source().error("soft::Loop", "Fail to create resource buffer: ",
								it->key);
						success = false;
					}
				}
			}

			for (auto &it : res->getImages()) {
				if (!it->image) {
					if (auto image = Rc<Image>::create(*_device, *it)) {
						it->image = move(image);
					} else {
						log::source().error("soft::Loop", "Fail to create resource image: ",
								it->key);
						success = false;
						continue;
					}
				}

				for (auto &view : it->views) {
					if (!view->view) {
						view->view = Rc<ImageView>::create(*_device, it->image,
								core::ImageViewInfo(*view));
					}
				}
			}
		}

		if (success) {
			for (auto &it : req->getTextureSetLayouts()) {
				if (it->layout) {
					continue;
				}

				// the builder pre-sizes compiledSamplers with nulls, fill by index
				{
					memory::context ctx(it->queue->pool);
					if (it->compiledSamplers.size() < it->samplers.size()) {
						it->compiledSamplers.resize(it->samplers.size());
					}
					for (size_t i = 0; i < it->samplers.size(); ++i) {
						if (!it->compiledSamplers[i]) {
							it->compiledSamplers[i] = _device->getSampler(it->samplers[i]);
						}
					}
				}

				if (auto layout = Rc<TextureSetLayout>::create(*_device, *it)) {
					it->layout = move(layout);
				} else {
					log::source().error("soft::Loop", "Fail to compile texture set layout: ",
							it->key);
					success = false;
				}
			}
		}

		if (success) {
			for (auto &pass : req->getPasses()) {
				if (!pass->impl) {
					pass->impl = Rc<RenderPass>::create(*_device, *pass);
				}

				for (auto &subpass : pass->subpasses) {
					for (auto &it : subpass->graphicPipelines) {
						if (auto pipeline = Rc<GraphicPipeline>::create(*_device, *it)) {
							it->pipeline = move(pipeline);
						} else {
							log::source().error("soft::Loop", "Fail to compile pipeline: ", it->key);
							success = false;
						}
					}

					// Compute is not part of the flat contract; reject the queue rather
					// than render a half-correct frame.
					if (!subpass->computePipelines.empty()) {
						log::source().error("soft::Loop",
								"Compute pipelines are not supported by the software backend: ",
								subpass->key);
						success = false;
					}
				}
			}
		}

		if (success) {
			auto self = const_cast<Loop *>(this);
			for (auto &it : req->getAttachments()) {
				if (it->type != core::AttachmentType::Material) {
					continue;
				}

				auto a = dynamic_cast<core::MaterialAttachment *>(it->attachment.get());
				if (!a || !a->getTargetLayout() || !a->getTargetLayout()->layout) {
					continue;
				}

				a->setCompiled(*_device);

				auto initial = a->getPredefinedMaterials();
				if (initial.empty()) {
					continue;
				}

				auto set = a->allocateSet(*_device, a->getTargetLayout()->imageCountIndexed);

				self->updateMaterialSet(set.get(), initial, SpanView<core::MaterialId>(),
						SpanView<core::MaterialId>());

				a->setMaterials(set);
			}
		}

		if (success) {
			req->setCompiled(*_device, nullptr);
		}

		if (cb) {
			cb(success);
		}
	}, const_cast<Loop *>(this), true);
}

bool Loop::updateMaterialSet(NotNull<core::MaterialSet> data,
		SpanView<Rc<core::Material>> materials, SpanView<core::MaterialId> dynamicMaterials,
		SpanView<core::MaterialId> materialsToRemove) {
	auto updated = data->updateMaterials(materials, dynamicMaterials, materialsToRemove,
			[&, this](const core::MaterialImage &image) -> Rc<core::ImageView> {
		for (auto &it : image.image->views) {
			if (*it == image.info || it->view->getInfo() == image.info) {
				return it->view;
			}
		}
		return Rc<ImageView>::create(*_device, image.image->image, image.info);
	});

	if (updated.empty()) {
		return false;
	}

	auto layout = data->getTargetLayout();

	for (auto &it : data->getLayouts()) {
		it.set = layout->layout->acquireSet(*_device);
		it.set->write(it);
	}

	auto owner = data->getOwner();
	for (auto &it : updated) {
		// A removed material is in the list only so the descriptors above are rewritten. It has no
		// buffer to regenerate, and its images may be gone with the resource that revoked them.
		if (data->getMaterialById(it->getId()) != it.get()) {
			continue;
		}

		auto bufferData = owner->getMaterialData(it.get());
		if (bufferData.empty()) {
			continue;
		}

		auto target = owner->allocateMaterialPersistentBuffer(it.get());
		if (!target) {
			log::source().error("soft::Loop", "Fail to allocate material buffer for material: ",
					it->getId());
			continue;
		}

		auto buf = target.get_cast<Buffer>();
		auto size = sprt::min(uint64_t(bufferData.size()), buf->getSize());
		sprt::memcpy(buf->getData(), bufferData.data(), size_t(size));
	}

	return true;
}

void Loop::compileMaterials(Rc<core::MaterialInputData> &&req,
		const Vector<Rc<DependencyEvent>> &deps) const {
	auto loop = const_cast<Loop *>(this);
	loop->performOnThread([loop, req = sp::move(req), deps = deps]() mutable {
		bool success = false;
		auto attachment = req->attachment;
		if (!attachment->getMaterials()) {
			log::source().error("soft::Loop",
					"compileMaterials: attachment was not compiled with its queue");
		} else {
			auto newSet = attachment->cloneSet(attachment->getMaterials());

			loop->updateMaterialSet(newSet.get(), req->materialsToAddOrUpdate,
					req->dynamicMaterialsToUpdate, req->materialsToRemove);

			attachment->setMaterials(newSet);
			success = true;
		}

		if (req->callback) {
			req->callback();
		}

		loop->signalDependencies(deps, nullptr, success);
	}, loop, false);
	// Not immediate: the caller (updateDynamicImage) holds the attachment's dynamic-tracker
	// mutex, and updateMaterials re-locks it through addDynamicTracker
}

void Loop::compileImage(const Rc<core::DynamicImage> &image, Function<void(bool)> &&cb) const {
	performOnThread([this, image, cb = sp::move(cb)]() mutable {
		auto info = image->getInfo();

		auto img = Rc<Image>::create(*_device, info.key, core::ImageInfoData(info));
		if (!img) {
			log::source().error("soft::Loop", "compileImage: fail to create image");
			if (cb) {
				cb(false);
			}
			return;
		}

		image->acquireData([&](BytesView data) {
			if (data.empty()) {
				return;
			}
			auto size = sprt::min(size_t(data.size()), size_t(img->getView().size()));
			sprt::memcpy(img->getData(), data.data(), size);
		});

		image->setImage(img.get());

		if (cb) {
			cb(true);
		}
	}, const_cast<Loop *>(this), true);
}

void Loop::updateImage(const Rc<core::DynamicImage> &image, BytesView data,
		Function<void(bool)> &&cb) const {
	// Copy at call time: the task below runs on the loop thread, and the caller's staging buffer is
	// rewritten next frame. Bytes(n) + memcpy, not the iterator constructor: at -O0 the iterator
	// path costs two orders of magnitude more for a frame-sized buffer.
	Bytes copy(data.size());
	if (!data.empty()) {
		sprt::memcpy(copy.data(), data.data(), data.size());
	}

	performOnThread([this, image, copy = sp::move(copy), cb = sp::move(cb)]() mutable {
		swapImageData(image, BytesView(copy), false, sp::move(cb));
	}, const_cast<Loop *>(this), true);
}

void Loop::updateImageStable(const Rc<core::DynamicImage> &image, BytesView data,
		Function<void(bool)> &&cb) const {
	// The caller keeps `data` valid until the next call (staging ring, one frame of headroom), so
	// the instance image can be pointed straight at it instead of copying.
	performOnThread([this, image, data, cb = sp::move(cb)]() mutable {
		swapImageData(image, data, true, sp::move(cb));
	}, const_cast<Loop *>(this), true);
}

/* Publish `bytes` as the content of an already compiled DynamicImage. Loop thread.

`external` hands the instance image the caller's slot instead of copying into it; it is only taken
when the slot can back the whole image, because from then on the image HAS no storage of its own
(see Image::setExternalData) and a later short frame must not be written through getData().

The instance image is reused rather than replaced: a new Image re-hashes MaterialInfo, the material
set rebinds a turn later, and the screen paints black and then clone-sets on every frame. The loop
FIFO is what serializes the write against the raster passes. */
void Loop::swapImageData(const Rc<core::DynamicImage> &image, BytesView bytes, bool external,
		Function<void(bool)> &&cb) const {
	auto info = image->getInfo();

	if (auto inst = image->getInstance()) {
		auto img = dynamic_cast<Image *>(inst->data.image.get());
		if (img && img->getInfo().extent == info.extent && img->getInfo().format == info.format) {
			auto required = img->getRequiredSize();
			if (external && bytes.size() >= required) {
				img->setExternalData(const_cast<uint8_t *>(bytes.data()), img->getStride(),
						bytes.size());
				if (cb) {
					cb(true);
				}
				return;
			}
			if (!img->isExternal()) {
				auto size = sprt::min(size_t(bytes.size()), required);
				if (size > 0) {
					sprt::memcpy(img->getData(), bytes.data(), size);
				}
				if (cb) {
					cb(true);
				}
				return;
			}
			// Bound to a previous caller slot and this frame cannot back the image: rebuild below
			// rather than write through getData(), which still points into that slot.
		}
	}

	auto img = Rc<Image>::create(*_device, info.key, core::ImageInfoData(info));
	if (!img) {
		log::source().error("soft::Loop", "updateImage: fail to create image");
		if (cb) {
			cb(false);
		}
		return;
	}

	auto size = sprt::min(size_t(bytes.size()), size_t(img->getView().size()));
	if (size > 0) {
		sprt::memcpy(img->getData(), bytes.data(), size);
	}

	if (image->getInstance()) {
		core::ImageViewInfo viewInfo;
		viewInfo.setup(img->getInfo());
		viewInfo.setup(core::ColorMode::SolidColor, true);

		auto view = Rc<ImageView>::create(*_device, Rc<core::ImageObject>(img.get()), viewInfo);
		image->updateInstance(*const_cast<Loop *>(this), img, nullptr, nullptr,
				Vector<Rc<DependencyEvent>>(), sp::move(view));
	} else {
		image->setImage(img.get());
	}

	if (cb) {
		cb(true);
	}
}

void Loop::runRenderQueue(Rc<FrameRequest> &&req, uint64_t gen, Function<void(bool)> &&cb) {
	performOnThread([this, req = sp::move(req), gen, cb = sp::move(cb)]() mutable {
		if (!_running.load()) {
			return;
		}

		auto frame = makeFrame(move(req), gen);
		if (frame && cb) {
			frame->setCompleteCallback([this, cb = sp::move(cb)](FrameHandle &handle) {
				if (!_running.load()) {
					return;
				}
				cb(handle.isValid());
			});
		}
		if (frame) {
			frame->update(true);
		}
	}, this, true);
}

void Loop::performInQueue(Rc<sprt::dispatch::Task> &&task) const {
	if (!_running.load()) {
		task->cancel();
		return;
	}

	_looper->performAsync(move(task));
}

void Loop::performInQueue(Function<void()> &&func, Ref *target) const {
	if (!_running.load()) {
		return;
	}

	_looper->performAsync(sp::move(func), target);
}

void Loop::performOnThread(Function<void()> &&func, Ref *target, bool immediate,
		StringView tag) const {
	if (!_running.load()) {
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
	if (!_device) {
		return nullptr;
	}
	return Rc<FrameHandle>::create(*this, *_device, move(req), gen);
}

Rc<core::Framebuffer> Loop::acquireFramebuffer(const PassData *data,
		SpanView<Rc<core::ImageView>> views) {
	return _frameCache->acquireFramebuffer(data, views);
}

void Loop::releaseFramebuffer(Rc<core::Framebuffer> &&fb) {
	_frameCache->releaseFramebuffer(sp::move(fb));
}

auto Loop::acquireImage(const ImageAttachment *a, const AttachmentHandle *h,
		const core::ImageInfoData &i) -> Rc<ImageStorage> {
	auto views = a->getImageViews(i);
	return _frameCache->acquireImage(a->getId(), i, views);
}

void Loop::releaseImage(Rc<ImageStorage> &&image) {
	performOnThread([this, image = sp::move(image)]() mutable {
		_frameCache->releaseImage(sp::move(image));
	}, this, true);
}

Rc<core::Semaphore> Loop::makeSemaphore() { return _device->makeSemaphore(); }

core::ImageFormat Loop::getCommonFormat() const { return _info->defaultFormat; }

SpanView<core::ImageFormat> Loop::getSupportedDepthStencilFormat() const {
	// Empty by construction: see Device::init.
	return _device->getSupportedDepthStencilFormat();
}

Rc<core::Fence> Loop::acquireFence(core::FenceType type) {
	auto fence = Rc<Fence>::create(*_device, type);
	if (!fence) {
		return nullptr;
	}

	fence->setFrame([guard = Rc<Loop>(this), f = fence.get()]() mutable {
		guard->scheduleFence(Rc<core::Fence>(f));
		return true;
	}, [] { }, 0);

	return fence;
}

void Loop::signalDependencies(const Vector<Rc<DependencyEvent>> &deps, Queue *q, bool success) {
	if (deps.empty()) {
		return;
	}

	performOnThread([this, deps, q = Rc<Queue>(q), success]() {
		for (auto &ev : deps) {
			if (!ev->signal(q, success)) {
				continue;
			}

			auto it = _dependencyRequests.find(ev.get());
			if (it == _dependencyRequests.end()) {
				continue;
			}

			auto requests = sp::move(it->second);
			_dependencyRequests.erase(it);

			for (auto &req : requests) {
				if (!success) {
					req->success = false;
				}
				++req->signaled;
				if (req->signaled == uint32_t(req->events.size()) && req->callback) {
					req->callback(req->success);
					req->callback = nullptr;
				}
			}
		}
	}, const_cast<Loop *>(this), true);
}

void Loop::waitForDependencies(const Vector<Rc<DependencyEvent>> &deps, Function<void(bool)> &&cb) {
	if (deps.empty()) {
		if (cb) {
			cb(true);
		}
		return;
	}

	performOnThread([this, deps, cb = sp::move(cb)]() mutable {
		auto req = Rc<DependencyRequest>::alloc();
		req->events = deps;
		req->callback = sp::move(cb);

		for (auto &ev : req->events) {
			if (ev->isSignaled()) {
				if (!ev->isSuccessful()) {
					req->success = false;
				}
				++req->signaled;
			} else {
				auto it = _dependencyRequests.find(ev.get());
				if (it == _dependencyRequests.end()) {
					_dependencyRequests.emplace(ev.get(), Vector<Rc<DependencyRequest>>{req});
				} else {
					it->second.emplace_back(req);
				}
			}
		}

		if (req->signaled == uint32_t(req->events.size()) && req->callback) {
			req->callback(req->success);
			req->callback = nullptr;
		}
	}, const_cast<Loop *>(this), true);
}

void Loop::waitIdle() {
	performOnThread([this] {
		if (_device) {
			_device->waitIdle();
		}
	}, this, true);
}

void Loop::captureImage(Function<void(const core::ImageInfoData &info, BytesView view)> &&cb,
		const Rc<core::ImageObject> &image, core::AttachmentLayout l) {
	performOnThread([cb = sp::move(cb), image]() mutable {
		auto img = image.get_cast<Image>();
		if (!img) {
			log::source().error("soft::Loop", "captureImage: not a software image");
			cb(core::ImageInfoData(), BytesView());
			return;
		}

		// No staging copy and no layout transition: the frame was rasterized straight into this
		// memory, so the caller can read it where it lies.
		cb(img->getInfo(), img->getView());
	}, this, true);
}

void Loop::captureBuffer(Function<void(const core::BufferInfo &info, BytesView view)> &&cb,
		const Rc<core::BufferObject> &buffer) {
	performOnThread([cb = sp::move(cb), buffer]() mutable {
		auto buf = buffer.get_cast<Buffer>();
		if (!buf) {
			log::source().error("soft::Loop", "captureBuffer: not a software buffer");
			cb(core::BufferInfo(), BytesView());
			return;
		}

		cb(buf->getInfo(), buf->getView());
	}, this, true);
}

Rc<core::PresentationEngine> Loop::makePresentationEngine(NotNull<core::PresentationWindow> w,
		core::PresentationOptions opts) {
	if (opts.headless) {
		return Rc<HeadlessPresentationEngine>::create(this, _device.get(), w, opts);
	}
	return Rc<PresentationEngine>::create(this, _device.get(), w, opts);
}

} // namespace stappler::xenolith::soft
