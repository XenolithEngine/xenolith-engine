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

#include "XLCompositorDamage.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::compositor {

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

static bool normalizeExact(Vector<URect> &rects) {
	Vector<URect> result;
	for (const auto &rect : rects) {
		Vector<URect> pending{rect};
		for (const auto &covered : result) {
			Vector<URect> remaining;
			for (const auto &r : pending) {
				auto cut = raster::intersectRects(r, covered);
				if (!cut.width || !cut.height) {
					remaining.emplace_back(r);
					continue;
				}
				const auto right = r.x + r.width;
				const auto bottom = r.y + r.height;
				const auto cutRight = cut.x + cut.width;
				const auto cutBottom = cut.y + cut.height;
				if (cut.y > r.y) { remaining.emplace_back(r.x, r.y, r.width, cut.y - r.y); }
				if (cutBottom < bottom) { remaining.emplace_back(r.x, cutBottom, r.width, bottom - cutBottom); }
				if (cut.x > r.x) { remaining.emplace_back(r.x, cut.y, cut.x - r.x, cut.height); }
				if (cutRight < right) { remaining.emplace_back(cutRight, cut.y, right - cutRight, cut.height); }
			}
			pending = sp::move(remaining);
			if (pending.empty()) { break; }
		}
		for (auto &r : pending) { result.emplace_back(r); }
	}
	rects = sp::move(result);
	return true;
}

bool CompositorDamage::update(const PlaneSetInput *input, uint64_t swapchain, uint32_t slot,
		Extent2 extent, Vector<URect> &redraw, core::FrameRequest::PresentDamage &present, bool forceFull, bool exact) {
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
			|| forceFull;
	Vector<URect> rects;
	if (!full) {
		bool samePlanes = planes.size() == _planes.size();
		for (size_t i = 0; samePlanes && i < planes.size(); ++i) {
			samePlanes = planes[i].plane == _planes[i].plane;
		}
		if (!samePlanes && !exact) {
			for (auto &it : _planes) { CompositorDamage_push(rects, it.dst, extent); }
			for (auto &it : planes) { CompositorDamage_push(rects, it.dst, extent); }
		} else {
			if (!samePlanes) {
				for (auto &old : _planes) {
					if (sprt::find_if(planes.begin(), planes.end(), [&](const auto &n) { return n.plane == old.plane; }) == planes.end()) {
						CompositorDamage_push(rects, old.dst, extent);
					}
				}
			}
			Vector<URect> changed;
			for (size_t i = 0; i < planes.size(); ++i) {
				auto &n = planes[i];
				auto it = samePlanes ? _planes.begin() + i : sprt::find_if(_planes.begin(), _planes.end(),
						[&](const auto &o) { return o.plane == n.plane; });
				if (it == _planes.end()) {
					CompositorDamage_push(rects, n.dst, extent);
					continue;
				}
				auto &o = *it;
				if (!samePlanes && exact) {
					for (size_t j = i + 1; j < planes.size(); ++j) {
						auto oldNext = sprt::find_if(_planes.begin(), it,
								[&](const auto &old) { return old.plane == planes[j].plane; });
						if (oldNext != it) {
							CompositorDamage_push(rects, o.dst, extent);
							CompositorDamage_push(rects, oldNext->dst, extent);
						}
					}
				}
				if (o.src != n.src || o.dst != n.dst || o.alpha != n.alpha || o.blend != n.blend
						|| o.extent != n.extent || o.source != n.source) {
					CompositorDamage_push(rects, o.dst, extent);
					CompositorDamage_push(rects, n.dst, extent);
					continue;
				}
				if (o.serial == n.serial) {
					continue;
				}
				changed.clear();
				const bool scaled = n.src.width != n.dst.width || n.src.height != n.dst.height;
				if ((scaled && !exact) || !n.src.width || !n.src.height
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
						const auto left = uint32_t(uint64_t(x0 - n.src.x) * n.dst.width / n.src.width);
						const auto top = uint32_t(uint64_t(y0 - n.src.y) * n.dst.height / n.src.height);
						const auto right = uint32_t((uint64_t(x1 - n.src.x) * n.dst.width + n.src.width - 1)
								/ n.src.width);
						const auto bottom = uint32_t((uint64_t(y1 - n.src.y) * n.dst.height + n.src.height - 1)
								/ n.src.height);
						CompositorDamage_push(rects,
								IRect{n.dst.x + int32_t(left), n.dst.y + int32_t(top), right - left, bottom - top},
								extent);
					}
				}
			}
		}
		full = !(exact ? normalizeExact(rects) : normalize(rects, extent));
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
	return exact ? normalizeExact(redraw) : normalize(redraw, extent);
}

void CompositorDamage::invalidate(uint64_t swapchain, uint32_t slot) {
	sprt::unique_lock lock(_mutex);
	if (swapchain == _swapchain && slot < _slots.size()) {
		_slots[slot] = 0;
	}
}

} // namespace stappler::xenolith::compositor
