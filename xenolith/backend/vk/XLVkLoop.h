/**
Copyright (c) 2022 Roman Katuntsev <sbkarr@stappler.org>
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

#ifndef XENOLITH_BACKEND_VK_XLVKLOOP_H_
#define XENOLITH_BACKEND_VK_XLVKLOOP_H_

#include "XLVk.h"
#include "XLVkInstance.h"
#include "XLVkSync.h"
#include "XLCoreLoop.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::vk {

class Device;

// Optimal-tiling features of the core formats, indexed by VkFormat.
static constexpr uint32_t FormatFeatureCount = uint32_t(VK_FORMAT_ASTC_12x12_SRGB_BLOCK) + 1;

// What a table of those features says about one format and a set of usages.
SP_PUBLIC core::ImageFormatSupport getImageFormatSupport(SpanView<VkFormatFeatureFlags>,
		core::ImageFormat, core::ImageUsage);

class SP_PUBLIC Loop : public core::Loop {
public:
	struct Timer;
	struct Internal;

	virtual ~Loop();

	virtual bool init(NotNull<sprt::dispatch::Looper>, NotNull<core::Instance>,
			Rc<LoopInfo> &&) override;

	virtual void run() override;
	virtual void stop() override;

	virtual bool isRunning() const override;

	virtual void compileResource(Rc<core::Resource> &&req, Function<void(bool)> && = nullptr,
			bool preload = false) const override;
	virtual void compileQueue(const Rc<Queue> &req,
			Function<void(bool)> && = nullptr) const override;

	virtual void compileMaterials(Rc<core::MaterialInputData> &&req,
			const Vector<Rc<DependencyEvent>> & = Vector<Rc<DependencyEvent>>()) const override;
	virtual void compileImage(const Rc<core::DynamicImage> &,
			Function<void(bool)> && = nullptr) const override;
	virtual void updateImage(const Rc<core::DynamicImage> &, BytesView,
			Function<void(bool)> && = nullptr) const override;
	// Empty pixels compile the image. Staged updates are copied by the compositor pass.
	void transferPlaneImage(const Rc<core::DynamicImage> &, BytesView,
			Function<void(bool)> &&, bool stageForComposition = false) const;

	// run frame with RenderQueue
	virtual void runRenderQueue(Rc<FrameRequest> &&req, uint64_t gen = 0,
			Function<void(bool)> && = nullptr) override;

	virtual void performInQueue(Rc<sprt::dispatch::Task> &&) const override;
	virtual void performInQueue(Function<void()> &&func, Ref *target = nullptr) const override;

	virtual void performOnThread(Function<void()> &&func, Ref *target = nullptr,
			bool immediate = false, StringView tag = SP_FUNC) const override;

	virtual Rc<FrameHandle> makeFrame(Rc<FrameRequest> &&, uint64_t gen) override;

	virtual Rc<core::Framebuffer> acquireFramebuffer(const PassData *,
			SpanView<Rc<core::ImageView>>) override;
	virtual void releaseFramebuffer(Rc<core::Framebuffer> &&) override;

	virtual Rc<ImageStorage> acquireImage(const ImageAttachment *, const AttachmentHandle *,
			const core::ImageInfoData &) override;
	virtual void releaseImage(Rc<ImageStorage> &&) override;

	virtual Rc<core::Semaphore> makeSemaphore() override;

	virtual core::ImageFormat getCommonFormat() const override;

	virtual SpanView<core::ImageFormat> getSupportedDepthStencilFormat() const override;

	virtual core::ImageFormatSupport getImageFormatSupport(core::ImageFormat,
			core::ImageUsage) const override;

	virtual Rc<core::Fence> acquireFence(core::FenceType) override;

	virtual void signalDependencies(const Vector<Rc<DependencyEvent>> &, Queue *,
			bool success) override;
	virtual void waitForDependencies(const Vector<Rc<DependencyEvent>> &,
			Function<void(bool)> &&) override;

	virtual void waitIdle() override;

	virtual void captureImage(Function<void(const ImageInfoData &info, BytesView view)> &&cb,
			const Rc<core::ImageObject> &image, core::AttachmentLayout l) override;
	virtual void captureImage(Function<void(const ImageInfoData &info, BytesView view)> &&cb,
			const Rc<core::ImageObject> &image, core::AttachmentLayout l, uint32_t level) override;

	virtual void captureBuffer(Function<void(const BufferInfo &info, BytesView view)> &&cb,
			const Rc<core::BufferObject> &) override;

	virtual Rc<core::PresentationEngine> makePresentationEngine(NotNull<core::PresentationWindow>,
			core::PresentationOptions) override;

	// Null when no device could be created for the loop.
	Device *getDevice() const;

protected:
	using core::Loop::init;

	void performInit();
	void finalizeInit();

	// Copied from the device on the loop's thread and read from any other once published.
	void publishFormatFeatures(SpanView<VkFormatFeatureFlags>);

	Internal *_internal = nullptr;

	VkFormatFeatureFlags _formatFeatures[FormatFeatureCount] = {};
	sprt::atomic<bool> _formatFeaturesReady = false;
};

} // namespace stappler::xenolith::vk

#endif /* XENOLITH_BACKEND_VK_XLVKLOOP_H_ */
