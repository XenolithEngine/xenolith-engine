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

#ifndef XENOLITH_BACKEND_SOFT_XLSOFTQUEUEPASS_H_
#define XENOLITH_BACKEND_SOFT_XLSOFTQUEUEPASS_H_

#include "XLSoftDevice.h"
#include "XLSoftPipeline.h"
#include "XLCoreQueuePass.h"
#include "XLCoreAttachment.h"
#include "SPRaster.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

class SwapchainImage;

}

namespace STAPPLER_VERSIONIZED stappler::xenolith::soft {

class Loop;

// The render pass has no state to hold: it only identifies the pass inside the frame graph, the
// same way the WebGPU one does.
class SP_PUBLIC RenderPass final : public core::RenderPass {
public:
	virtual ~RenderPass() = default;

	bool init(Device &, const core::QueuePassData &);
};

// "Recording" here means building a DrawList. The subpass callback of the 2d renderer appends to
// it, and the pass executes the whole list at submit time, in order - which is exactly the
// painter's order the flat queue promises.
class SP_PUBLIC CommandBuffer final : public core::CommandBuffer {
public:
	virtual ~CommandBuffer() = default;

	bool init(Device &);

	void setTarget(const raster::Target &target) { _target = target; }
	const raster::Target &getTarget() const { return _target; }

	raster::DrawList &getDrawList() { return _drawList; }
	const raster::DrawList &getDrawList() const { return _drawList; }

	// Current clip, already intersected with the target extent. Commands appended by the renderer
	// pick it up when they are emitted.
	void setScissor(const URect &);
	const URect &getScissor() const { return _scissor; }

	// Content the recorder had to leave out (a material mid-rebind, a glyph not in the store). An
	// empty list with drops keeps the previous frame; an empty list without them is an empty scene.
	void addDropped(uint32_t count) { _dropped += count; }
	uint32_t getDropped() const { return _dropped; }

protected:
	Device *_device = nullptr;
	raster::Target _target;
	raster::DrawList _drawList;
	URect _scissor;
	uint32_t _dropped = 0;
};

class SP_PUBLIC QueuePassHandle : public core::QueuePassHandle {
public:
	virtual ~QueuePassHandle() = default;

	// Scene-space scissor -> target pixels, honouring the surface pre-rotation. Must match
	// vk::QueuePassHandle.
	static URect rotateScissor(const core::FrameConstraints &constraints, const URect &scissor);

	virtual bool prepare(core::FrameQueue &, Function<void(bool)> &&) override;
	virtual void submit(core::FrameQueue &, Rc<core::FrameSync> &&,
			Function<void(bool)> &&onSubmited, Function<void(bool)> &&onComplete) override;

protected:
	// per-subpass recording hook: the default runs SubpassData::commandsCallback
	virtual void recordSubpass(core::FrameQueue &, const core::SubpassData &, CommandBuffer &);

	// One subpass recorded and not yet rasterized.
	struct RasterItem {
		raster::Target target;
		Rc<CommandBuffer> buffer;
		Vector<URect> redrawAreas;
		bool clear = false;
		Color4F clearColor;
		raster::TilingInfo tiling;
	};

	// The subpass's single colour output as a rasterizer target. Logs and returns false when it has
	// none, several, or one that is not a software image in a rasterizable format.
	bool resolveOutputTarget(const core::SubpassData &, raster::Target &,
			core::ImageAttachment ** = nullptr) const;

	// The pass wrote its output itself, not through a direct scanout: present() must copy it.
	static void markShadowComposed();

	// The swapchain image this pass presents, or null.
	core::SwapchainImage *getPresentedImage(core::FrameQueue &) const;

	// Resolve the subpass output into a rasterizer target and record it. Returns false when it has
	// no usable colour output; leaves `item.buffer` empty when there is nothing to draw, which ends
	// the pass.
	bool prepareSubpass(core::FrameQueue &, const core::SubpassData &, RasterItem &item);

	// Apply the load op and rasterize on this thread, the pool joining in.
	void rasterize(core::FrameQueue &, RasterItem &);

	// Rasterize the subpasses from `index` on, one at a time, on the looper's pool only; the pass
	// is submitted from the last completion, on the loop thread.
	void rasterizeAsync(Rc<core::FrameQueue> &&, size_t index, Function<void(bool)> &&onSubmited,
			Function<void(bool)> &&onComplete);

	// Arm the fence and report the pass submitted; the pixels are written by then.
	void finishSubmit(core::FrameQueue &, bool success, Function<void(bool)> &&onSubmited,
			Function<void(bool)> &&onComplete);

	void handleSubpassRasterized(core::FrameQueue &, TimeInterval, SpanView<URect> areas,
			const raster::TilingStats &);

	// Regions of the target this frame has to repaint, from the swapchain's damage tracker; pairwise
	// disjoint, so each can be rasterized separately. Returns false when the image already holds
	// this frame and it can be skipped.
	bool computeRedrawArea(core::FrameQueue &, const raster::Target &, Vector<URect> &areas);

	// Called after every subpass that actually rasterized, so a subclass can report the frame's
	// cost. Not called for frames the damage tracker skipped.
	virtual void handlePassRasterized(core::FrameQueue &) { }

	Device *_device = nullptr;
	Loop *_softLoop = nullptr;

	// Last rasterized frame, for handlePassRasterized. Summed across every region of the frame.
	raster::FillStats _frameFill;
	Extent2 _frameSurface;
};

class SP_PUBLIC ImageAttachment
	: public core::AttachmentTyped<core::AttachmentHandle, core::ImageAttachment> {
public:
	virtual ~ImageAttachment() = default;
};

} // namespace stappler::xenolith::soft

#endif /* XENOLITH_BACKEND_SOFT_XLSOFTQUEUEPASS_H_ */
