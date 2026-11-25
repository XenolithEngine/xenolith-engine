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
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 SOFTWARE.
 **/

#include "XLRemoteWindow.h"
#include "XLRemoteSession.h"
#include "XLClientAppThread.h"
#include "XLServerAppThread.h"
#include "XLRemoteSerialize.h"
#include "XLCoreDynamicImage.h"
#include "XLCoreLoop.h"
#include "XLCoreMaterial.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith {

static constexpr uint64_t s_imageSessionBytes = 32 * 1'024 * 1'024;
static constexpr uint64_t s_imageReplyTimeout = 10'000'000;

void RemoteWindow::compileImage(const Rc<core::DynamicImage> &image, Function<void(bool)> &&cb) {
	if (!cb) {
		cb = [](bool) { };
	}
	auto peer = _thread->getServerInfo();
	if (!image || !peer || !peer->supportsDynamicImages() || _images.count(image.get())
			|| _images.size() >= 16) {
		cb(false);
		return;
	}
	auto info = image->getInfo();
	if (info.format != core::ImageFormat::R8G8B8A8_UNORM || !info.extent.width
			|| !info.extent.height || info.extent.width > 4'096 || info.extent.height > 4'096
			|| info.extent.depth != 1 || info.arrayLayers.get() != 1 || info.mipLevels.get() != 1
			|| uint64_t(info.extent.width) * info.extent.height * 4
					> remote::QueueCodec::ResourceUploadMaxBytes) {
		cb(false);
		return;
	}
	Value request;
	request.setInteger(int64_t(_id), "window");
	request.setInteger(info.extent.width, "width");
	request.setInteger(info.extent.height, "height");
	image->acquireData([&](BytesView pixels) { request.setBytes(pixels, "pixels"); });
	remote::ImageUpload upload;
	if (!remote::decodeImageUpload(request, upload, true)) {
		cb(false);
		return;
	}
	auto state = Rc<ImageState>::alloc();
	state->image = image;
	state->busy = true;
	_images.emplace(image.get(), state);
	auto answer = [self = Rc<RemoteWindow>(this), state, cb](const remote::MessageHeader &h,
						  BytesView data) {
		state->busy = false;
		const auto value = remote::readMessagePayload<Interface>(data);
		auto id = value.getInteger("image");
		auto it = self->_images.find(state->image.get());
		bool alive = it != self->_images.end() && it->second == state;
		bool ok = !remote::isError(h) && id > 0 && alive;
		if (ok) {
			state->id = uint64_t(id);
			auto factory = self->_thread->getSharedObjects();
			state->image->setImage(factory->makeImage(state->id, state->image->getInfo()));
			factory->registerDynamicImage(state->id, state->image->getInstance());
		} else if (alive) {
			self->_images.erase(it);
		}
		if (!remote::isError(h) && id > 0 && !alive) {
			Value release;
			release.setInteger(int64_t(self->_id), "window");
			release.setInteger(id, "image");
			self->_thread->sendMessageWithReply(remote::Domain::Window,
					toInt(remote::WindowCode::ReleaseImage), release,
					[](const remote::MessageHeader &, BytesView) { }, s_imageReplyTimeout);
		}
		cb(ok);
	};
	if (!_thread->sendMessageWithReply(remote::Domain::Window,
				toInt(remote::WindowCode::CompileImage), request, sp::move(answer),
				s_imageReplyTimeout)) {
		_images.erase(image.get());
		cb(false);
	}
}

void RemoteWindow::updateImage(const Rc<core::DynamicImage> &image, BytesView pixels,
		Function<void(bool)> &&cb) {
	if (!cb) {
		cb = [](bool) { };
	}
	auto it = _images.find(image.get());
	if (it == _images.end() || !it->second->id || it->second->busy) {
		cb(false);
		return;
	}
	auto state = it->second;
	auto extent = image->getExtent();
	if (pixels.size() != uint64_t(extent.width) * extent.height * 4) {
		cb(false);
		return;
	}
	Value request;
	request.setInteger(int64_t(_id), "window");
	request.setInteger(int64_t(state->id), "image");
	request.setInteger(extent.width, "width");
	request.setInteger(extent.height, "height");
	request.setBytes(pixels, "pixels");
	state->busy = true;
	if (!_thread->sendMessageWithReply(remote::Domain::Window,
				toInt(remote::WindowCode::UpdateImage), request,
				[self = Rc<RemoteWindow>(this), state, cb](const remote::MessageHeader &h,
						BytesView) {
		state->busy = false;
		auto it = self->_images.find(state->image.get());
		cb(!remote::isError(h) && it != self->_images.end() && it->second == state);
	},
				s_imageReplyTimeout)) {
		state->busy = false;
		cb(false);
	}
}

void RemoteWindow::releaseImage(const Rc<core::DynamicImage> &image) {
	auto it = _images.find(image.get());
	if (it == _images.end()) {
		return;
	}
	auto state = it->second;
	_images.erase(it);
	state->image->finalize();
	if (!state->id) {
		return;
	}
	_thread->getSharedObjects()->forgetImage(state->id);
	Value request;
	request.setInteger(int64_t(_id), "window");
	request.setInteger(int64_t(state->id), "image");
	_thread->sendMessageWithReply(remote::Domain::Window, toInt(remote::WindowCode::ReleaseImage),
			request, [](const remote::MessageHeader &, BytesView) { }, s_imageReplyTimeout);
}

void RemoteSession::retireImage(uint64_t id) {
	auto it = _images.find(id);
	if (it == _images.end()) {
		return;
	}
	it->second->retired = true;
	if (it->second->busy || it->second->pendingBindings) {
		return;
	}
	auto state = it->second;
	Vector<Rc<core::MaterialInputData>> removals;
	if (auto registry = _host->getSharedObjects()) {
		auto window = registry->getWindows().find(state->window);
		if (window != registry->getWindows().end()) {
			for (auto id : window->second.queues) {
				auto queue = registry->resolveQueue(id);
				if (!queue) {
					continue;
				}
				for (auto &entry : queue->materials) {
					auto request = Rc<core::MaterialInputData>::alloc();
					request->setAttachment(entry.first);
					if (auto materials = entry.first->getMaterials()) {
						for (auto &material : materials->getMaterials()) {
							for (auto &image : material.second->getImages()) {
								if (image.dynamic && image.dynamic->image == state->image) {
									request->materialsToRemove.emplace_back(material.first);
									break;
								}
							}
						}
					}
					if (!request->materialsToRemove.empty()) {
						removals.emplace_back(request);
					}
				}
			}
		}
	}
	state->pendingMaterials = unsigned(removals.size());
	if (removals.empty()) {
		finishRetiringImage(id);
		return;
	}
	state->busy = true;
	for (auto &request : removals) {
		request->callback = [self = Rc<RemoteSession>(this), host = Rc<ServerAppThread>(_host),
									state, id] {
			host->performOnAppThread([self, state, id] {
				if (--state->pendingMaterials == 0) {
					state->busy = false;
					self->finishRetiringImage(id);
				}
			}, self);
		};
		_host->getGlLoop()->compileMaterials(sp::move(request));
	}
}

void RemoteSession::finishRetiringImage(uint64_t id) {
	auto it = _images.find(id);
	if (it == _images.end()) {
		return;
	}
	if (auto registry = _host->getSharedObjects()) {
		auto window = registry->getWindows().find(it->second->window);
		if (window != registry->getWindows().end()) {
			for (auto queueId : window->second.queues) {
				auto queue = registry->resolveQueue(queueId);
				if (!queue) {
					continue;
				}
				for (auto &attachment : queue->materials) {
					if (auto set = attachment.first->getMaterials()) {
						for (auto &material : set->getMaterials()) {
							for (auto &image : material.second->getImages()) {
								if (image.dynamic && image.dynamic->image == it->second->image) {
									return;
								}
							}
						}
					}
				}
			}
		}
	}
	if (auto registry = _host->getSharedObjects()) {
		if (auto object = registry->resolveObject(id)) {
			registry->drop(object);
		}
	}
	if (auto registry = _host->getSharedObjects()) {
		for (auto &view : it->second->views) {
			if (auto object = registry->resolveObject(view.second)) {
				registry->drop(object);
			}
		}
	}
	it->second->image->finalize();
	_imageBytes -= it->second->bytes;
	_images.erase(it);
}

void RemoteSession::releaseWindowImages(uint64_t window) {
	Vector<uint64_t> ids;
	for (auto &it : _images) {
		if (!window || window == it.second->window) {
			ids.emplace_back(it.first);
		}
	}
	for (auto id : ids) { retireImage(id); }
}

void RemoteSession::retainImageMaterials(core::MaterialInputData &request,
		const Set<uint64_t> &images) {
	if (images.empty()) {
		return;
	}
	for (auto id : images) {
		auto it = _images.find(id);
		if (it != _images.end()) {
			++it->second->pendingBindings;
		}
	}
	request.callback = [self = Rc<RemoteSession>(this), host = Rc<ServerAppThread>(_host), images] {
		host->performOnAppThread([self, images] {
			for (auto id : images) {
				auto it = self->_images.find(id);
				if (it == self->_images.end()) {
					continue;
				}
				if (it->second->pendingBindings) {
					--it->second->pendingBindings;
				}
				if (it->second->retired) {
					self->retireImage(id);
				}
			}
		}, self);
	};
}

void RemoteSession::pinDynamicImages() {
	auto registry = _host->getSharedObjects();
	if (!registry) {
		return;
	}
	for (auto &it : _images) {
		if (it.second->retired) {
			continue;
		}
		if (auto instance = it.second->image->getInstance()) {
			registry->pinObject(instance->data.image.get(), it.first);
		}
	}
}

Rc<core::DynamicImageInstance> RemoteSession::resolveDynamicImage(uint64_t id, uint64_t window,
		const core::ImageViewInfo &view) {
	auto it = _images.find(id);
	if (it == _images.end() || it->second->retired || it->second->window != window) {
		return nullptr;
	}
	if ((view.format != core::ImageFormat::Undefined
				&& view.format != core::ImageFormat::R8G8B8A8_UNORM)
			|| view.type != core::ImageViewType::ImageView2D || view.baseArrayLayer.get() != 0
			|| (view.layerCount.get() != 1 && view.layerCount != core::ArrayLayers::max())
			|| toInt(view.r) > 6 || toInt(view.g) > 6 || toInt(view.b) > 6 || toInt(view.a) > 6) {
		return nullptr;
	}
	auto instance = it->second->image->getInstance();
	if (!instance || !instance->data.image) {
		return nullptr;
	}
	auto normalized = instance->data.image->getViewInfo(view);
	auto &views = it->second->views;
	if (views.find(normalized) == views.end()) {
		if (views.size() >= 16) {
			return nullptr;
		}
		views.emplace(normalized, _host->getSharedObjects()->allocateId());
	}
	return instance;
}

void RemoteSession::pinDynamicImageViews(const core::MaterialSet &set) {
	auto registry = _host->getSharedObjects();
	if (!registry) {
		return;
	}
	for (auto &material : set.getMaterials()) {
		for (auto &image : material.second->getImages()) {
			if (!image.dynamic || !image.view) {
				continue;
			}
			for (auto &entry : _images) {
				if (image.dynamic->image != entry.second->image) {
					continue;
				}
				registry->pinObject(image.image->image.get(), entry.first);
				auto view = entry.second->views.find(image.info);
				if (view != entry.second->views.end()) {
					registry->pinObject(image.view.get(), view->second);
				}
			}
		}
	}
}

void RemoteSession::handleDynamicImage(const remote::MessageHeader &h, BytesView payload) {
	auto refuse = [&](remote::WindowError error = remote::WindowError::SerializationFailed) {
		remoteSendError(remote::Domain::Window, toInt(error), h.serial);
	};
	if (payload.size() > remote::QueueCodec::ResourceUploadMaxBytes + 1'024) {
		refuse();
		return;
	}
	const auto request = remote::readMessagePayload<Interface>(payload);
	auto registry = _host->getSharedObjects();
	auto window = uint64_t(request.getInteger("window"));
	if (!registry || !registry->isWindowOwned(window, _id)) {
		refuse(remote::WindowError::InvalidObjecthandle);
		return;
	}
	auto code = remote::WindowCode(h.code);
	auto id = uint64_t(request.getInteger("image"));
	if (code == remote::WindowCode::ReleaseImage) {
		auto it = _images.find(id);
		if (it == _images.end() || it->second->retired || it->second->window != window) {
			refuse(remote::WindowError::InvalidObjecthandle);
			return;
		}
		retireImage(id);
		remoteSendCborReply(h.serial, remote::Domain::Window, h.code, Value(true));
		return;
	}
	bool create = code == remote::WindowCode::CompileImage;
	remote::ImageUpload upload;
	if (!remote::decodeImageUpload(request, upload, create) || !_host->getGlLoop()) {
		refuse();
		return;
	}
	Rc<DynamicImageState> state;
	if (create) {
		uint64_t reserved = upload.pixels.size() * 2;
		if (_images.size() >= 16 || reserved > s_imageSessionBytes - _imageBytes) {
			refuse();
			return;
		}
		state = Rc<DynamicImageState>::alloc();
		state->window = window;
		state->bytes = reserved;
		state->image = Rc<core::DynamicImage>::create([&](core::DynamicImage::Builder &builder) {
			auto info =
					core::ImageInfo(core::ImageFormat::R8G8B8A8_UNORM, core::ImageUsage::Sampled);
			info.extent = Extent3(upload.width, upload.height, 1);
			return builder.setImage("remote-video", sp::move(info), upload.pixels) != nullptr;
		});
		if (!state->image) {
			refuse();
			return;
		}
		id = registry->allocateId();
		_images.emplace(id, state);
		_imageBytes += reserved;
	} else {
		auto it = _images.find(id);
		if (it == _images.end() || it->second->retired || it->second->window != window
				|| it->second->busy) {
			refuse(remote::WindowError::InvalidObjecthandle);
			return;
		}
		state = it->second;
		if (state->image->getExtent() != Extent3(upload.width, upload.height, 1)) {
			refuse();
			return;
		}
		state->busy = true;
	}
	auto complete = [host = Rc<ServerAppThread>(_host), self = Rc<RemoteSession>(this), state, id,
							serial = h.serial, code = h.code](bool ok) {
		host->performOnAppThread([host, self, state, id, serial, code, ok] {
			state->busy = false;
			if (!ok || state->retired || self->isClosed()) {
				self->retireImage(id);
				if (!self->isClosed()) {
					self->remoteSendError(remote::Domain::Window,
							toInt(remote::WindowError::SerializationFailed), serial);
				}
				return;
			}
			self->pinDynamicImages();
			Value result;
			result.setInteger(int64_t(id), "image");
			self->remoteSendCborReply(serial, remote::Domain::Window, code, result);
		}, self);
	};
	if (create) {
		_host->getGlLoop()->compileImage(state->image, sp::move(complete));
	} else {
		_host->getGlLoop()->updateImage(state->image, upload.pixels, sp::move(complete));
	}
}

} // namespace stappler::xenolith
