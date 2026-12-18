#include "XLCommon.h"
#include "render/ResourceUploadLayout.h"
#include "XLDirector.h"
#include "XLClientAppThread.h"
#include "XLRemoteWindow.h"
#include "XLRemoteConnection.h"
#include "XLCoreDynamicImage.h"
#include "XLRemoteObject.h"
#include "XLRemoteSerialize.h"
#include "XL2dCommandList.h"
#include <stdlib.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::app {

class DefaultViewSprite : public basic2d::Sprite {
protected:
	Vector<core::MaterialImage> getMaterialImages() const override {
		auto images = Sprite::getMaterialImages();
		if (::getenv("XL_DYNAMIC_DEFAULT_VIEW")) {
			for (auto &image : images) {
				image.info.format = core::ImageFormat::Undefined;
				image.info.layerCount = core::ArrayLayers::max();
			}
		}
		return images;
	}
};

bool ResourceUploadLayout::init() {
	if (!TestLayout::init()) {
		return false;
	}
	_sprite = addChild(Rc<DefaultViewSprite>::create());
	_sprite->setAnchorPoint(Anchor::Middle);
	_sprite->setContentSize(Size2(128, 128));
	return true;
}

void ResourceUploadLayout::handleEnter(Scene *scene) {
	TestLayout::handleEnter(scene);
	_dynamicMode = ::getenv("XL_DYNAMIC_IMAGE_TEST") != nullptr;
	unsigned variant = ::getenv("XL_UPLOAD_VARIANT") ? 1 : 0;
	if (_dynamicMode) {
		_sprite->addCommandFlags(CommandFlags::AlwaysDirty);
		uploadDynamic(128, 128, variant);
		return;
	}
	_texture = _director->getResourceCache()->addExternalImage("upload-quadrants",
			core::ImageInfo(Extent2(128, 128), core::ImageFormat::R8G8B8A8_UNORM,
					core::ImageUsage::Sampled),
			[variant](uint8_t *ptr, uint64_t, const core::ImageData::DataCallback &cb) {
		Bytes pixels(128 * 128 * 4);
		constexpr uint8_t colors[4][4] = {
			{230, 20, 40, 255},
			{20, 210, 60, 255},
			{30, 70, 230, 255},
			{240, 190, 20, 255},
		};
		for (unsigned y = 0; y < 128; ++y) {
			for (unsigned x = 0; x < 128; ++x) {
				::memcpy(pixels.data() + (y * 128 + x) * 4,
						colors[((y >= 64) * 2 + (x >= 64) + variant) % 4], 4);
			}
		}
		if (ptr) {
			::memcpy(ptr, pixels.data(), pixels.size());
		} else {
			cb(pixels);
		}
	}, TimeInterval(), TemporaryResourceFlags::CompileWhenAdded);
	_sprite->setTexture(Rc<Texture>(_texture));
}

void ResourceUploadLayout::handleContentSizeDirty() {
	TestLayout::handleContentSizeDirty();
	_sprite->setPosition(Vec2(getWorkSize().width / 2, getWorkSize().height / 2));
}

void ResourceUploadLayout::handleExit() {
	if (_dynamic) { _director->getRenderServer()->releaseImage(_dynamic); }
	TestLayout::handleExit();
}

void ResourceUploadLayout::uploadDynamic(unsigned width, unsigned height, unsigned variant, bool trace) {
	if (_busy || !width || !height || width > 512 || height > 512) { return; }
	Bytes pixels(size_t(width) * height * 4);
	constexpr uint8_t colors[4][4] = {{230, 20, 40, 255}, {20, 210, 60, 255},
		{30, 70, 230, 255}, {240, 190, 20, 255}};
	for (unsigned y = 0; y < height; ++y) {
		for (unsigned x = 0; x < width; ++x) {
			::memcpy(pixels.data() + (y * width + x) * 4,
					colors[((y >= height / 2) * 2 + (x >= width / 2) + variant) % 4], 4);
		}
	}
	auto server = _director->getRenderServer();
	bool create = !_dynamic || _dynamic->getExtent() != Extent3(width, height, 1);
	if (create) {
		_sprite->setTexture(static_cast<Texture *>(nullptr));
		if (_dynamic) { server->releaseImage(_dynamic); }
		_dynamic = Rc<core::DynamicImage>::create([&](core::DynamicImage::Builder &builder) {
			builder.setImage("dynamic-test", core::ImageInfo(Extent2(width, height),
					core::ImageFormat::R8G8B8A8_UNORM, core::ImageUsage::Sampled), BytesView(pixels));
			return true;
		});
	}
	_busy = true;
	auto complete = [self = Rc<ResourceUploadLayout>(this), create](bool ok) {
		self->_busy = false;
		self->_ok = ok;
		if (ok) {
			++self->_updates;
			if (create) {
				self->_texture = Rc<Texture>::create(self->_dynamic);
				self->_sprite->setTexture(Rc<Texture>(self->_texture));
			}
			self->_sprite->markSceneChanged();
		}
	};
	if (create) {
		server->compileImage(_dynamic, sp::move(complete));
	} else {
		if (trace) {
			if (auto window = dynamic_cast<RemoteWindow *>(server)) {
				auto batch = Rc<core::InputTraceBatch>::alloc();
				batch->samples.emplace_back().source.origin = 1;
				window->setVideoInputTrace(_dynamic, sp::move(batch));
			}
		}
		server->updateImage(_dynamic, pixels, sp::move(complete));
	}
}

void ResourceUploadLayout::registerCommands() {
	addCommand("materials", "Send a material protocol payload", [this](Value &&args) {
		auto app = dynamic_cast<ClientAppThread *>(_director->getApplication());
		auto window = dynamic_cast<RemoteWindow *>(_director->getRenderServer());
		if (!app || !window || !app->getConnection()) { return Value(false); }
		args.setInteger(int64_t(window->getServerId()), "window");
		return Value(app->getConnection()->sendCborMessage(remote::Domain::Window,
				toInt(remote::WindowCode::CompileMaterials), args) == remote::GlobalError::Ok);
	}, true);
	addCommand("release", "Retire a dynamic image", [this](Value &&) {
		if (_busy || !_dynamic) { return Value(false); }
		_sprite->setTexture(static_cast<Texture *>(nullptr));
		_director->getRenderServer()->releaseImage(_dynamic);
		_dynamic = nullptr;
		_texture = nullptr;
		return Value(true);
	}, true);

	addCommand("update", "Update a bounded dynamic image", [this](Value &&args) {
		uploadDynamic(unsigned(args.getInteger("width", 128)), unsigned(args.getInteger("height", 128)),
				unsigned(args.getInteger("variant")), args.getBool("trace"));
		return Value(true);
	}, true);
	addCommand("raw", "Send a dynamic-image protocol request", [this](Value &&args) {
		auto app = dynamic_cast<ClientAppThread *>(_director->getApplication());
		auto window = dynamic_cast<RemoteWindow *>(_director->getRenderServer());
		if (!app || !window || _busy) { return Value(false); }
		auto code = uint8_t(args.getInteger("code", toInt(remote::WindowCode::UpdateImage)));
		if (code < 21 || code > 23) { return Value(false); }
		args.setInteger(args.getInteger("window", window->getServerId()), "window");
		auto length = args.getInteger("length", 4);
		if (length < 0 || length > 16 * 1024 * 1024) { return Value(false); }
		args.setBytes(Bytes(size_t(length), 255), "pixels");
		_busy = true;
		_rawReply = Value();
		if (!app->sendMessageWithReply(remote::Domain::Window, code, args,
				[self = Rc<ResourceUploadLayout>(this)](const remote::MessageHeader &header, BytesView bytes) {
			self->_busy = false;
			self->_rawReply = remote::readMessagePayload<Interface>(bytes);
			if (!self->_rawReply.isDictionary()) { self->_rawReply = Value(); }
			self->_rawReply.setBool(remote::isError(header), "error");
		}, 10'000'000)) { _busy = false; return Value(false); }
		return Value(true);
	}, true);
	addCommand("state", "Whether the uploaded image is compiled", [this](Value &&) {
		Value value;
		value.setBool(_busy, "busy");
		value.setBool(_ok, "ok");
		value.setInteger(int64_t(_updates), "updates");
		value.setValue(_rawReply, "reply");
		value.setInteger(int64_t(_dynamic && _dynamic->getInstance() ? _dynamic->getInstance()->data.image->getIndex() : 0), "image");
		value.setBool(_texture && _texture->isLoaded(), "loaded");
		static constexpr uint8_t pixel[4] = {255, 255, 255, 255};
		auto dynamic = Rc<core::DynamicImage>::create([](core::DynamicImage::Builder &builder) {
			builder.setImageByRef("pending-atlas",
					core::ImageInfo(Extent2(1, 1), core::ImageFormat::R8G8B8A8_UNORM,
							core::ImageUsage::Sampled),
					BytesView(pixel, 4));
			return true;
		});
		auto texture = Rc<Texture>::create(dynamic);
		bool pending = !texture->isLoaded() && texture->getIndex() == 0;
		auto image = Rc<remote::Image>::create(987, dynamic->getInfo());
		dynamic->setImage(image);
		bool ready = texture->isLoaded() && texture->getIndex() == image->getIndex();
		dynamic->finalize();
		value.setBool(pending && ready && !texture->isLoaded() && texture->getIndex() == 0,
				"dynamicLifetime");
		auto empty = Rc<basic2d::FrameContextHandle2d>::alloc();
		auto decoded = Rc<basic2d::FrameContextHandle2d>::alloc();
		bool roundtrip = false;
		empty->serialize([&](BytesView bytes) {
			roundtrip =
					decoded->deserialize(bytes) && decoded->commands && decoded->commands->empty();
		});
		value.setBool(roundtrip, "emptyFrame");
		return value;
	}, true);
}

} // namespace stappler::xenolith::app
