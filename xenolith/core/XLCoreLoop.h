/**
 Copyright (c) 2023-2025 Stappler LLC <admin@stappler.dev>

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

#ifndef XENOLITH_CORE_XLCORELOOP_H_
#define XENOLITH_CORE_XLCORELOOP_H_

#include "XLCoreQueueData.h"
#include "XLCoreAttachment.h"
#include "XLCoreInstance.h"
#include "XLCoreMaterial.h"
#include "XLCoreFrameCache.h"

#include <sprt/runtime/window/gapi.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

class Loop;
class Device;
class PresentationEngine;
class PresentationWindow;
class PlaneFrame;

class SP_PUBLIC Loop : public sprt::window::gapi::Loop {
public:
	using FrameCache = core::FrameCache;
	using FrameRequest = core::FrameRequest;
	using ImageStorage = core::ImageStorage;
	using Queue = core::Queue;
	using FrameHandle = core::FrameHandle;
	using PassData = core::QueuePassData;
	using ImageAttachment = core::ImageAttachment;
	using AttachmentHandle = core::AttachmentHandle;
	using DependencyEvent = core::DependencyEvent;
	using LoopInfo = core::LoopInfo;

	virtual ~Loop();

	virtual bool init(NotNull<sprt::dispatch::Looper>, NotNull<Instance>, Rc<LoopInfo> &&);

	Instance *getInstance() const { return _instance; }
	FrameCache *getFrameCache() const { return _frameCache; }
	sprt::dispatch::Looper *getLooper() const { return _looper; }

	bool isOnThisThread() const;

	virtual bool isRunning() const { return false; }

	// in preload mode, resource will be prepared for transfer immediately in caller's thread
	// (device will allocate transfer buffer then fill it with resource data)
	// do not use reload with main thread
	virtual void compileResource(Rc<Resource> &&req, Function<void(bool)> &&,
			bool preload = false) const = 0;
	virtual void compileQueue(const Rc<Queue> &req, Function<void(bool)> && = nullptr) const = 0;

	virtual void compileMaterials(Rc<MaterialInputData> &&req,
			const Vector<Rc<DependencyEvent>> & = Vector<Rc<DependencyEvent>>()) const = 0;
	virtual void compileImage(const Rc<DynamicImage> &,
			Function<void(bool)> && = nullptr) const = 0;

	// Swap compiled DynamicImage content (per-frame video). Default: fail.
	virtual void updateImage(const Rc<DynamicImage> &, BytesView,
			Function<void(bool)> && = nullptr) const;

	// Like updateImage, but `data` must stay valid until the next call.
	// Soft backend skips the per-frame copy; others fall through to updateImage.
	virtual void updateImageStable(const Rc<DynamicImage> &image, BytesView data,
			Function<void(bool)> &&cb = nullptr) const;

	// run frame with RenderQueue
	virtual void runRenderQueue(Rc<FrameRequest> &&req, uint64_t gen = 0,
			Function<void(bool)> && = nullptr) = 0;

	virtual void performInQueue(Rc<sprt::dispatch::Task> &&) const = 0;
	virtual void performInQueue(Function<void()> &&func, Ref *target = nullptr) const = 0;

	virtual void performOnThread(Function<void()> &&func, Ref *target = nullptr,
			bool immediate = false, StringView tag = SP_FUNC) const = 0;

	virtual Rc<FrameHandle> makeFrame(Rc<FrameRequest> &&, uint64_t gen) = 0;

	virtual Rc<Framebuffer> acquireFramebuffer(const PassData *, SpanView<Rc<ImageView>>) = 0;
	virtual void releaseFramebuffer(Rc<Framebuffer> &&) = 0;

	virtual Rc<ImageStorage> acquireImage(const ImageAttachment *, const AttachmentHandle *,
			const ImageInfoData &) = 0;
	virtual void releaseImage(Rc<ImageStorage> &&) = 0;

	virtual Rc<Semaphore> makeSemaphore() = 0;

	virtual Rc<Fence> acquireFence(FenceType) = 0;

	virtual ImageFormat getCommonFormat() const = 0;

	virtual SpanView<ImageFormat> getSupportedDepthStencilFormat() const = 0;

	// Can the device create an image of this format for all of `usage`. Safe from any thread;
	// Unknown until the device is up, and always Unknown on a backend that cannot ask.
	virtual ImageFormatSupport getImageFormatSupport(ImageFormat, ImageUsage) const;

	virtual void signalDependencies(const Vector<Rc<DependencyEvent>> &, Queue *, bool success) = 0;
	virtual void waitForDependencies(const Vector<Rc<DependencyEvent>> &,
			Function<void(bool)> &&) = 0;

	virtual void run() = 0;
	virtual void waitIdle() = 0;
	virtual void stop() = 0;

	virtual void captureImage(const FileInfo &file, const Rc<core::ImageObject> &image,
			core::AttachmentLayout l);
	virtual void captureImage(Function<void(const ImageInfoData &info, BytesView view)> &&cb,
			const Rc<ImageObject> &image, AttachmentLayout l) = 0;

	// One mip level with all its array layers; the callback is given the level's extent. A backend
	// that does not read levels answers level 0 and an empty view for the others.
	virtual void captureImage(Function<void(const ImageInfoData &info, BytesView view)> &&cb,
			const Rc<ImageObject> &image, AttachmentLayout l, uint32_t level);
	virtual void captureBuffer(Function<void(const BufferInfo &info, BytesView view)> &&cb,
			const Rc<BufferObject> &) = 0;

	virtual Rc<PresentationEngine> makePresentationEngine(NotNull<PresentationWindow>,
			PresentationOptions) = 0;

protected:
// Uncomment to track retain/release cycles
#if SPRT_REF_DEBUG
	virtual bool isRetainTrackerEnabled() const override { return true; }
#endif

	Rc<Instance> _instance;
	Rc<FrameCache> _frameCache;
	sprt::dispatch::Looper *_looper = nullptr;

	size_t cancelPlaneFrameLocks();

private:
	friend class PlaneFrame;
	bool addPlaneFrameWaiter(PlaneFrame &);
	void removePlaneFrameWaiter(PlaneFrame &);

	struct PlaneFrameWaiters {
		Rc<PlaneFrame> frame;
		size_t count = 0;
	};
	sprt::mutex _planeWaiterMutex;
	Map<PlaneFrame *, PlaneFrameWaiters> _planeWaiters;
	bool _planeWaitersClosed = false;
};

} // namespace stappler::xenolith::core

#endif /* XENOLITH_CORE_XLCORELOOP_H_ */
