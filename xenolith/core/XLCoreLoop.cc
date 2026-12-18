/**
 Copyright (c) 2023 Stappler LLC <admin@stappler.dev>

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

#include "XLCoreLoop.h"
#include "XLCorePlaneSource.h"
#include "XLCoreInstance.h"
#include "XLCoreDynamicImage.h"
#include "SPBitmap.h"

#include <sprt/runtime/dispatch/looper.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

Loop::~Loop() { log::source().debug("core::Loop", "~Loop"); }

bool Loop::init(NotNull<sprt::dispatch::Looper> looper, NotNull<Instance> inst,
		Rc<LoopInfo> &&info) {
	_instance = inst;
	_info = move(info);
	_looper = looper;
	return true;
}

bool Loop::isOnThisThread() const { return _looper->isOnThisThread(); }

bool Loop::addPlaneFrameWaiter(PlaneFrame &frame) {
	sprt::unique_lock lock(_planeWaiterMutex);
	if (_planeWaitersClosed) {
		return false;
	}
	auto it = _planeWaiters.find(&frame);
	if (it == _planeWaiters.end()) {
		_planeWaiters.emplace(&frame, PlaneFrameWaiters{Rc<PlaneFrame>(&frame), 1});
	} else {
		++it->second.count;
	}
	return true;
}

void Loop::removePlaneFrameWaiter(PlaneFrame &frame) {
	sprt::unique_lock lock(_planeWaiterMutex);
	auto it = _planeWaiters.find(&frame);
	if (it != _planeWaiters.end() && --it->second.count == 0) {
		_planeWaiters.erase(it);
	}
}

size_t Loop::cancelPlaneFrameLocks() {
	Map<PlaneFrame *, PlaneFrameWaiters> pending;
	{
		sprt::unique_lock lock(_planeWaiterMutex);
		_planeWaitersClosed = true;
		pending = sp::move(_planeWaiters);
	}
	size_t cancelled = 0;
	for (auto &it : pending) {
		cancelled += it.second.frame->cancelLocks(*this);
	}
	return cancelled;
}

void Loop::updateImage(const Rc<DynamicImage> &, BytesView,
		Function<void(bool)> &&cb) const {
	log::source().warn("core::Loop", "updateImage is not implemented by this backend");
	if (cb) {
		cb(false);
	}
}

void Loop::updateImageStable(const Rc<DynamicImage> &image, BytesView data,
		Function<void(bool)> &&cb) const {
	updateImage(image, data, sp::move(cb));
}

ImageFormatSupport Loop::getImageFormatSupport(ImageFormat, ImageUsage) const {
	return ImageFormatSupport::Unknown;
}

void Loop::captureImage(const FileInfo &file, const Rc<core::ImageObject> &image,
		core::AttachmentLayout l) {
	auto path = file.path.str<Interface>();
	auto cat = file.category;
	captureImage([path, cat](const ImageInfoData &info, BytesView view) mutable {
		if (!StringView(path).ends_with(".png")) {
			path = path + String(".png");
		}
		saveImage(FileInfo{path, cat}, info, view);
	}, image, l);
}

void Loop::captureImage(Function<void(const ImageInfoData &info, BytesView view)> &&cb,
		const Rc<ImageObject> &image, AttachmentLayout l, uint32_t level) {
	if (level == 0) {
		captureImage(sp::move(cb), image, l);
	} else {
		cb(image->getInfo(), BytesView());
	}
}

} // namespace stappler::xenolith::core
