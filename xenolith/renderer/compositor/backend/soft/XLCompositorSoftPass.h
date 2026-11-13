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

#ifndef XENOLITH_RENDERER_COMPOSITOR_BACKEND_SOFT_XLCOMPOSITORSOFTPASS_H_
#define XENOLITH_RENDERER_COMPOSITOR_BACKEND_SOFT_XLCOMPOSITORSOFTPASS_H_

#include "XLCompositorQueue.h"

#if MODULE_XENOLITH_RENDERER_COMPOSITOR_SOFT

#include "XLSoftQueuePass.h"
#include "XLCoreFrameRequest.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::compositor::soft {

namespace sf = stappler::xenolith::soft;

// What each output image holds, so that a frame composes only what changed since that image's
// last frame, and nothing when the planes show what they showed.
class SP_PUBLIC CompositorDamage {
public:
	static constexpr uint32_t History = 8;
	static constexpr size_t MaxRects = 8;

	// The regions of image `slot` of the swapchain of `serial` to compose for `input`, pairwise disjoint; empty
	// when it already holds this frame. False: the whole image. `present` is what changed since
	// the previous frame.
	bool update(const PlaneSetInput *, uint64_t swapchain, uint32_t slot, Extent2,
			Vector<URect> &redraw, core::FrameRequest::PresentDamage &present);

	// The image was not composed: it holds nothing known.
	void invalidate(uint64_t swapchain, uint32_t slot);

	// At most MaxRects pairwise disjoint regions; false when they would cover most of the image.
	static bool normalize(Vector<URect> &, Extent2);

protected:
	struct PlaneRecord {
		uint32_t plane = 0;
		uint64_t serial = 0;
		Rc<core::PlaneSource> source;
		URect src;
		IRect dst;
		float alpha = 1.0f;
		PlaneBlend blend = PlaneBlend::Opaque;
		Extent2 extent;
	};

	struct HistoryEntry {
		uint64_t frame = 0;
		Vector<URect> rects;
		bool full = true;
	};

	sprt::mutex _mutex;
	uint64_t _frame = 0;
	bool _valid = false;
	Color4F _background;
	Extent2 _extent;
	Vector<PlaneRecord> _planes;
	HistoryEntry _history[History];
	uint64_t _swapchain = 0;
	Vector<uint64_t> _slots; // the frame each image holds, 0 - unknown
};

// Blends the planes of a PlaneSetInput into the output image, in row bands on the thread pool.
class SP_PUBLIC CompositorPassHandle : public sf::QueuePassHandle {
public:
	virtual ~CompositorPassHandle() = default;

	virtual bool prepare(core::FrameQueue &, Function<void(bool)> &&) override;
	virtual void submit(core::FrameQueue &, Rc<core::FrameSync> &&,
			Function<void(bool)> &&onSubmited, Function<void(bool)> &&onComplete) override;

protected:
	const core::AttachmentHandle *_planeSet = nullptr;
};

// One graphics pass with no programs and no pipelines: the output image and the plane set.
class SP_PUBLIC CompositorPass : public core::QueuePassTyped<CompositorPassHandle> {
public:
	static bool makeRenderQueue(core::Queue::Builder &, const CompositorQueueInfo &);

	virtual ~CompositorPass() = default;

	virtual bool init(core::Queue::Builder &, core::QueuePassBuilder &,
			const CompositorQueueInfo &);

	const core::AttachmentData *getOutput() const { return _output; }
	const core::AttachmentData *getPlaneSet() const { return _planeSet; }

	CompositorDamage &getDamage() { return _damage; }

protected:
	using core::QueuePass::init;

	CompositorDamage _damage;

	const core::AttachmentData *_output = nullptr;
	const core::AttachmentData *_planeSet = nullptr;
};

} // namespace stappler::xenolith::compositor::soft

#endif

#endif /* XENOLITH_RENDERER_COMPOSITOR_BACKEND_SOFT_XLCOMPOSITORSOFTPASS_H_ */
