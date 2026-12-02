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

#include "XLCompositorSoftPass.h"

#if MODULE_XENOLITH_RENDERER_COMPOSITOR_SOFT

#include "XLSoftObject.h"
#include "XLSoftDevice.h"
#include "XLCoreFrameQueue.h"

#include <sprt/runtime/dispatch/looper.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::compositor::soft {

static bool CompositorDamage_forceFull() {
	static const bool value = [] {
		auto env = ::getenv("XL_SOFT_FORCE_FULL_REDRAW");
		return env && StringView(env) != "0";
	}();
	return value;
}

static bool CompositorDamage_log() {
	static const bool value = [] {
		auto env = ::getenv("XL_SOFT_DAMAGE_LOG");
		return env && StringView(env) != "0";
	}();
	return value;
}

static void CompositorDamage_push(Vector<URect> &out, const IRect &rect, Extent2 extent) {
	auto x0 = sprt::max(rect.x, int32_t(0));
	auto y0 = sprt::max(rect.y, int32_t(0));
	auto x1 = sprt::min(int64_t(rect.x) + int64_t(rect.width), int64_t(extent.width));
	auto y1 = sprt::min(int64_t(rect.y) + int64_t(rect.height), int64_t(extent.height));
	if (x1 > x0 && y1 > y0) {
		out.emplace_back(URect{uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0)});
	}
}

static URect CompositorDamage_union(const URect &a, const URect &b) {
	auto x0 = sprt::min(a.x, b.x);
	auto y0 = sprt::min(a.y, b.y);
	auto x1 = sprt::max(a.x + a.width, b.x + b.width);
	auto y1 = sprt::max(a.y + a.height, b.y + b.height);
	return URect{x0, y0, x1 - x0, y1 - y0};
}

static uint64_t CompositorDamage_area(const URect &r) { return uint64_t(r.width) * r.height; }

bool CompositorDamage::normalize(Vector<URect> &rects, Extent2 extent) {
	// The pair whose union wastes the least, until the list fits.
	while (rects.size() > MaxRects) {
		size_t bestA = 0, bestB = 1;
		auto bestCost = maxOf<int64_t>();
		for (size_t a = 0; a < rects.size(); ++a) {
			for (size_t b = a + 1; b < rects.size(); ++b) {
				auto cost = int64_t(CompositorDamage_area(CompositorDamage_union(rects[a], rects[b])))
						- int64_t(CompositorDamage_area(rects[a]))
						- int64_t(CompositorDamage_area(rects[b]));
				if (cost < bestCost) {
					bestCost = cost;
					bestA = a;
					bestB = b;
				}
			}
		}
		rects[bestA] = CompositorDamage_union(rects[bestA], rects[bestB]);
		rects.erase(rects.begin() + bestB);
	}

	// Tiles of overlapping regions would be composed twice.
	Vector<URect> disjoint;
	for (auto &it : rects) {
		auto rect = it;
		bool merged = true;
		while (merged) {
			merged = false;
			for (size_t i = 0; i < disjoint.size(); ++i) {
				if (raster::intersectRects(disjoint[i], rect).width == 0) {
					continue;
				}
				rect = CompositorDamage_union(disjoint[i], rect);
				disjoint.erase(disjoint.begin() + i);
				merged = true;
				break;
			}
		}
		disjoint.emplace_back(rect);
	}
	rects = sp::move(disjoint);

	uint64_t covered = 0;
	for (auto &it : rects) { covered += CompositorDamage_area(it); }
	return covered * 4 <= uint64_t(extent.width) * extent.height * 3;
}

bool CompositorDamage::update(const PlaneSetInput *input, uint64_t swapchain, uint32_t slot,
		Extent2 extent, Vector<URect> &redraw, core::FrameRequest::PresentDamage &present) {
	Vector<PlaneRecord> planes;
	Color4F background = Color4F::BLACK;
	if (input) {
		background = input->background;
		for (auto &it : input->planes) {
			if (!it.frame) {
				continue;
			}
			planes.emplace_back(PlaneRecord{it.plane, it.frame->getSerial(), it.source, it.src,
				it.dst, it.alpha, it.blend, it.frame->getExtent()});
		}
	}

	sprt::unique_lock lock(_mutex);

	bool full = !_valid || background != _background || extent != _extent
			|| CompositorDamage_forceFull();
	Vector<URect> rects;
	if (!full) {
		bool samePlanes = planes.size() == _planes.size();
		for (size_t i = 0; samePlanes && i < planes.size(); ++i) {
			samePlanes = planes[i].plane == _planes[i].plane;
		}
		if (!samePlanes) {
			for (auto &it : _planes) { CompositorDamage_push(rects, it.dst, extent); }
			for (auto &it : planes) { CompositorDamage_push(rects, it.dst, extent); }
		} else {
			Vector<URect> changed;
			for (size_t i = 0; i < planes.size(); ++i) {
				auto &o = _planes[i];
				auto &n = planes[i];
				if (o.src != n.src || o.dst != n.dst || o.alpha != n.alpha || o.blend != n.blend
						|| o.extent != n.extent) {
					CompositorDamage_push(rects, o.dst, extent);
					CompositorDamage_push(rects, n.dst, extent);
					continue;
				}
				if (o.serial == n.serial) {
					continue;
				}
				changed.clear();
				if (n.src.width != n.dst.width || n.src.height != n.dst.height
						|| !n.source || !n.source->getDamage(o.serial, n.serial, changed)) {
					CompositorDamage_push(rects, n.dst, extent);
					continue;
				}
				// In the window's pixels: the part inside src lands at dst.
				for (auto &r : changed) {
					auto x0 = sprt::max(r.x, n.src.x);
					auto y0 = sprt::max(r.y, n.src.y);
					auto x1 = sprt::min(r.x + r.width, n.src.x + n.src.width);
					auto y1 = sprt::min(r.y + r.height, n.src.y + n.src.height);
					if (x1 > x0 && y1 > y0) {
						CompositorDamage_push(rects,
								IRect{n.dst.x + int32_t(x0 - n.src.x), n.dst.y + int32_t(y0 - n.src.y),
									x1 - x0, y1 - y0},
								extent);
					}
				}
			}
		}
		full = !normalize(rects, extent);
	}

	_planes = sp::move(planes);
	_background = background;
	_extent = extent;
	_valid = true;

	++_frame;
	auto &entry = _history[_frame % History];
	entry.frame = _frame;
	entry.full = full;
	entry.rects = full ? Vector<URect>() : rects;

	present.base = _frame - 1;
	present.serial = _frame;
	present.full = full;
	present.rects = sp::move(rects);

	if (swapchain != _swapchain) {
		_swapchain = swapchain;
		_slots.clear();
	}
	if (slot >= _slots.size()) {
		_slots.resize(slot + 1, 0);
	}
	auto held = _slots[slot];
	_slots[slot] = _frame;

	if (full || held == 0 || _frame - held > History) {
		return false;
	}

	redraw.clear();
	for (auto f = held + 1; f <= _frame; ++f) {
		auto &it = _history[f % History];
		if (it.frame != f || it.full) {
			return false;
		}
		for (auto &r : it.rects) { redraw.emplace_back(r); }
	}
	return normalize(redraw, extent);
}

void CompositorDamage::invalidate(uint64_t swapchain, uint32_t slot) {
	sprt::unique_lock lock(_mutex);
	if (swapchain == _swapchain && slot < _slots.size()) {
		_slots[slot] = 0;
	}
}

bool CompositorPass::makeRenderQueue(core::Queue::Builder &builder,
		const CompositorQueueInfo &info) {
	using namespace core;

	// The pass tracks the planes' damage itself (CompositorDamage), not the renderer's snapshots.
	builder.setDamageFlags(QueueDamageFlags::None);
	builder.setApi(InstanceApi::Software);

	builder.addPass("CompositorPass", PassType::Graphics, RenderOrderingHighest,
			[&](QueuePassBuilder &passBuilder) -> Rc<core::QueuePass> {
		return Rc<CompositorPass>::create(builder, passBuilder, info);
	});

	return true;
}

bool CompositorPass::init(core::Queue::Builder &queueBuilder, core::QueuePassBuilder &passBuilder,
		const CompositorQueueInfo &info) {
	using namespace core;

	_output =
			queueBuilder.addAttachemnt("Output", [&](AttachmentBuilder &builder) -> Rc<Attachment> {
		builder.defineAsOutput();

		// No clear: the pass writes every pixel, the background included.
		return Rc<sf::ImageAttachment>::create(builder,
				ImageInfo(info.extent, core::ForceImageUsage(core::ImageUsage::ColorAttachment),
						info.target->getCommonFormat()),
				core::ImageAttachment::AttachmentInfo{
					.initialLayout = AttachmentLayout::Undefined,
					.finalLayout = AttachmentLayout::PresentSrc,
					.clearOnLoad = false,
					.clearColor = info.background,
				});
	});

	_planeSet = queueBuilder.addAttachemnt(PlaneSetAttachmentName,
			[](AttachmentBuilder &builder) -> Rc<Attachment> {
		builder.defineAsInput();
		builder.setInputValidationCallback([](const AttachmentInputData *data) {
			return dynamic_cast<const PlaneSetInput *>(data) != nullptr;
		});
		return Rc<PlaneSetAttachment>::create(builder);
	});

	auto colorAttachment = passBuilder.addAttachment(_output);
	passBuilder.addAttachment(_planeSet);

	passBuilder.addSubpass([&](SubpassBuilder &subpassBuilder) {
		subpassBuilder.addColor(colorAttachment,
				AttachmentDependencyInfo{
					PipelineStage::ColorAttachmentOutput,
					AccessType::ColorAttachmentWrite,
					PipelineStage::ColorAttachmentOutput,
					AccessType::ColorAttachmentWrite,
					FrameRenderPassState::Submitted,
				},
				AttachmentLayout::ColorAttachmentOptimal);
	});

	return core::QueuePass::init(passBuilder);
}

bool CompositorPassHandle::prepare(core::FrameQueue &q, Function<void(bool)> &&cb) {
	if (auto planes = static_cast<CompositorPass *>(_queuePass.get())->getPlaneSet()) {
		_planeSet = getAttachmentHandle(planes);
	}
	return sf::QueuePassHandle::prepare(q, sp::move(cb));
}

// XL_WM_PROFILE=1: what each composed frame cost, and how the pool took it.
static bool CompositorPass_isProfiling() {
	static const bool s_profile = [] {
		auto value = ::getenv("XL_WM_PROFILE");
		return value && StringView(value) != "0";
	}();
	return s_profile;
}

void CompositorPassHandle::submit(core::FrameQueue &q, Rc<core::FrameSync> &&,
		Function<void(bool)> &&onSubmited, Function<void(bool)> &&onComplete) {
	raster::Target target;
	if (_data->subpasses.empty() || !resolveOutputTarget(*_data->subpasses.front(), target)) {
		finishSubmit(q, false, sp::move(onSubmited), sp::move(onComplete));
		return;
	}

	markShadowComposed();

	Rc<PlaneSetInput> input;
	if (_planeSet) {
		input = static_cast<PlaneSetInput *>(_planeSet->getInput());
	}

	Color4F background = Color4F::BLACK;
	Vector<BlendSource> sources;
	if (input) {
		background = input->background;
		for (auto &it : input->planes) {
			auto image = dynamic_cast<sf::Image *>(it.frame ? it.frame->getImage() : nullptr);
			if (!image) {
				continue;
			}

			// A frame drawn before a resize shows what it has.
			auto &extent = image->getInfo().extent;
			if (it.src.x >= extent.width || it.src.y >= extent.height) {
				continue;
			}

			BlendSource source;
			source.pixels = image->getData();
			source.stride = image->getStride();
			source.format = sf::getRasterFormat(image->getInfo().format);
			source.src = URect(it.src.x, it.src.y, sprt::min(it.src.width, extent.width - it.src.x),
					sprt::min(it.src.height, extent.height - it.src.y));
			source.origin = IVec2(it.dst.x, it.dst.y);
			if (it.src.width != it.dst.width || it.src.height != it.dst.height) {
				source.dstExtent = Extent2(it.dst.width, it.dst.height);
			}
			source.alpha = uint8_t(sprt::clamp(int32_t(it.alpha * 255.0f + 0.5f), 0, 255));
			source.blend = it.blend;
			sources.emplace_back(source);
		}
	}

	auto pass = static_cast<CompositorPass *>(_queuePass.get());
	auto request = q.getFrame()->getRequest();
	const auto extent = Extent2(target.width, target.height);
	uint64_t swapchain = 0;
	uint32_t slot = 0;
	Vector<URect> redraw;
	bool partial = false;
	if (auto image = getPresentedImage(q)) {
		swapchain = image->getSwapchain() ? image->getSwapchain()->getSerial() : 0;
		slot = image->getSwapchainSlot();
	}
	if (swapchain) {
		core::FrameRequest::PresentDamage present;
		partial = pass->getDamage().update(input.get(), swapchain, slot, extent, redraw, present);
		request->setPresentDamage(sp::move(present));
	}
	if (!partial) {
		redraw.clear();
		redraw.emplace_back(URect(0, 0, target.width, target.height));
	}

	if (CompositorDamage_log()) {
		uint64_t covered = 0;
		for (auto &it : redraw) { covered += CompositorDamage_area(it); }
		log::source().debug("compositor::soft", "damage: slot ", slot, ", ", redraw.size(),
				" region(s), ", covered * 100 / sprt::max(uint64_t(1), CompositorDamage_area(URect(0, 0, target.width, target.height))),
				"% of the image");
	}

	if (redraw.empty()) {
		request->setRedrawSkipped(true);
		finishSubmit(q, true, sp::move(onSubmited), sp::move(onComplete));
		return;
	}

	// Bands of whole rows, a few per worker: blending costs about the same everywhere, but a band
	// under an opaque plane is a row copy and one under several planes is not.
	auto looper = sprt::dispatch::Looper::getIfExists();
	auto workers = looper ? sprt::max(uint32_t(looper->getWorkersCount()), 1U) : 1U;

	raster::TiledDrawRequest req;
	req.target = target;
	req.regions = sp::move(redraw);
	req.tiling.width = 0;
	req.tiling.height = sprt::max(8U, (target.height + workers * 4 - 1) / (workers * 4));
	req.tiling.threads = 0;
	req.tileCallback = [input, sources = sp::move(sources),
							   background](const raster::Target &target, const URect &tile) {
		blendPlanes(target, sources, background, tile);
	};

	auto planeCount = input ? input->planes.size() : 0;
	auto started = sp::platform::clock(ClockType::Monotonic);
	auto job = raster::drawTiledAsync(sp::move(req),
			[this, queue = Rc<core::FrameQueue>(&q), onSubmited = sp::move(onSubmited),
					onComplete = sp::move(onComplete), started,
					planeCount, pass = Rc<CompositorPass>(pass), swapchain,
					slot](bool success, uint32_t, const raster::TilingStats &stats) mutable {
		if (!success && swapchain) {
			pass->getDamage().invalidate(swapchain, slot);
		}
		if (CompositorPass_isProfiling()) {
			log::source().debug("compositor::soft", "planes=", planeCount, " tiles=", stats.tiles,
					" workers=", stats.workers,
					" us=", sp::platform::clock(ClockType::Monotonic) - started);
		}
		finishSubmit(*queue, success, sp::move(onSubmited), sp::move(onComplete));
	},
			this);

	if (job) {
		_device->addRasterJob(sp::move(job));
	}
}

} // namespace stappler::xenolith::compositor::soft

#endif
