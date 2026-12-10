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

#include "XLRemoteSerialize.h"
#include "XLCoreQueuePass.h" // core::QueuePass stub for the mirror
#include "XLCoreAttachment.h" // complete core::Attachment (AttachmentData holds Rc<Attachment>)
#include "XLCoreMaterial.h" // complete core::MaterialSet/Material/MaterialAttachment for the codec

#include "SPData.h"
#include "SPString.h" // string::toUtf8 for the text-input codecs

namespace STAPPLER_VERSIONIZED stappler::xenolith::remote {

using DataValue = data::ValueTemplate<mem_std::Interface>;

static constexpr uint32_t kCodecVersion = 3;

// --- small helpers ---------------------------------------------------------

template <typename T>
static int64_t ei(T v) {
	return int64_t(sprt::toInt(v));
}

static DataValue bytesValue(BytesView v) { return DataValue(Bytes(v.data(), v.data() + v.size())); }

// indexed access into a flat-array node; bounds-checked, returns Null when out of range
static const DataValue &at(const DataValue &n, size_t i) { return n.getValue(i); }

// read a node-table reference index stored as a plain integer element; -1 (the "null ref" sentinel
// deref() expects) when absent. Do not use getInteger(def): the keyed getInteger(key, def) overload
// is a better match and would treat the default as an array index.
static int64_t refAt(const DataValue &n, size_t i) {
	auto &v = at(n, i);
	return v.isInteger() ? v.getInteger() : -1;
}

static BytesView bytesAt(const DataValue &n, size_t i) {
	auto &v = at(n, i);
	if (v.isBytes()) {
		auto &b = v.getBytes();
		return BytesView(b.data(), b.size());
	}
	return BytesView();
}

// All POD nodes below are encoded as compact flat arrays with a fixed field order
// (no per-field keys -> minimal CBOR footprint), same style as serializeFrameConstraints.

static DataValue depToValue(const core::AttachmentDependencyInfo &d) {
	// [iStage, iAccess, fStage, fAccess, req, lock]
	DataValue v(DataValue::Type::ARRAY);
	v.addInteger(ei(d.initialUsageStage));
	v.addInteger(ei(d.initialAccessMask));
	v.addInteger(ei(d.finalUsageStage));
	v.addInteger(ei(d.finalAccessMask));
	v.addInteger(ei(d.requiredRenderPassState));
	v.addInteger(ei(d.lockedRenderPassState));
	return v;
}

static core::AttachmentDependencyInfo valueToDep(const DataValue &v) {
	core::AttachmentDependencyInfo d;
	d.initialUsageStage = core::PipelineStage(at(v, 0).getInteger());
	d.initialAccessMask = core::AccessType(at(v, 1).getInteger());
	d.finalUsageStage = core::PipelineStage(at(v, 2).getInteger());
	d.finalAccessMask = core::AccessType(at(v, 3).getInteger());
	d.requiredRenderPassState = core::FrameRenderPassState(at(v, 4).getInteger());
	d.lockedRenderPassState = core::FrameRenderPassState(at(v, 5).getInteger());
	return d;
}

static DataValue samplerToValue(const core::SamplerInfo &s) {
	// [magFilter, minFilter, mipmapMode, u, v, w, mipLodBias, aniso, maxAniso,
	//  cmpEnable, cmpOp, minLod, maxLod]
	DataValue v(DataValue::Type::ARRAY);
	v.addInteger(ei(s.magFilter));
	v.addInteger(ei(s.minFilter));
	v.addInteger(ei(s.mipmapMode));
	v.addInteger(ei(s.addressModeU));
	v.addInteger(ei(s.addressModeV));
	v.addInteger(ei(s.addressModeW));
	v.addDouble(s.mipLodBias);
	v.addBool(s.anisotropyEnable);
	v.addDouble(s.maxAnisotropy);
	v.addBool(s.compareEnable);
	v.addInteger(ei(s.compareOp));
	v.addDouble(s.minLod);
	v.addDouble(s.maxLod);
	return v;
}

static core::SamplerInfo valueToSampler(const DataValue &v) {
	core::SamplerInfo s;
	s.magFilter = core::Filter(at(v, 0).getInteger());
	s.minFilter = core::Filter(at(v, 1).getInteger());
	s.mipmapMode = core::SamplerMipmapMode(at(v, 2).getInteger());
	s.addressModeU = core::SamplerAddressMode(at(v, 3).getInteger());
	s.addressModeV = core::SamplerAddressMode(at(v, 4).getInteger());
	s.addressModeW = core::SamplerAddressMode(at(v, 5).getInteger());
	s.mipLodBias = float(at(v, 6).getDouble());
	s.anisotropyEnable = at(v, 7).getBool();
	s.maxAnisotropy = float(at(v, 8).getDouble());
	s.compareEnable = at(v, 9).getBool();
	s.compareOp = core::CompareOp(at(v, 10).getInteger());
	s.minLod = float(at(v, 11).getDouble());
	s.maxLod = float(at(v, 12).getDouble());
	return s;
}

static DataValue imageViewInfoToValue(const core::ImageViewInfo &i) {
	// [format, type, r, g, b, a, baseLayer, layerCount]
	DataValue v(DataValue::Type::ARRAY);
	v.addInteger(ei(i.format));
	v.addInteger(ei(i.type));
	v.addInteger(ei(i.r));
	v.addInteger(ei(i.g));
	v.addInteger(ei(i.b));
	v.addInteger(ei(i.a));
	v.addInteger(int64_t(i.baseArrayLayer.get()));
	v.addInteger(int64_t(i.layerCount.get()));
	return v;
}

static core::ImageViewInfo valueToImageViewInfo(const DataValue &v) {
	core::ImageViewInfo i;
	i.format = core::ImageFormat(at(v, 0).getInteger());
	i.type = core::ImageViewType(at(v, 1).getInteger());
	i.r = core::ComponentMapping(at(v, 2).getInteger());
	i.g = core::ComponentMapping(at(v, 3).getInteger());
	i.b = core::ComponentMapping(at(v, 4).getInteger());
	i.a = core::ComponentMapping(at(v, 5).getInteger());
	i.baseArrayLayer = core::BaseArrayLayer(uint32_t(at(v, 6).getInteger()));
	i.layerCount = core::ArrayLayers(uint32_t(at(v, 7).getInteger()));
	return i;
}

// --- Resource codec --------------------------------------------------------

static DataValue encodeResourceValue(const core::Resource &res, ObjectRegistry &reg) {
	// [name, buffers[], images[]]
	DataValue root(DataValue::Type::ARRAY);
	root.addString(res.getName());

	DataValue buffers(DataValue::Type::ARRAY);
	for (auto bd : res.getBuffers()) {
		// [key, flags, usage, type, size, persistent, access, data, id]
		DataValue b(DataValue::Type::ARRAY);
		b.addString(bd->key);
		b.addInteger(ei(bd->flags));
		b.addInteger(ei(bd->usage));
		b.addInteger(ei(bd->type));
		b.addInteger(int64_t(bd->size));
		b.addBool(bd->persistent);
		b.addInteger(ei(bd->targetAccess));
		// Raw buffer data is not required by client -> null placeholder
		// b.addValue(bytesValue(bd->data));
		b.addValue(DataValue());
		b.addInteger(int64_t(reg.share(bd->buffer.get())));
		buffers.addValue(sp::move(b));
	}
	root.addValue(sp::move(buffers));

	DataValue images(DataValue::Type::ARRAY);
	for (auto id : res.getImages()) {
		// [key, format, iflags, imageType, w, h, d, mips, layers, samples, tiling,
		//  usage, passType, hints, access, layout, data, id, views[]]
		DataValue im(DataValue::Type::ARRAY);
		im.addString(id->key);
		im.addInteger(ei(id->format));
		im.addInteger(ei(id->flags));
		im.addInteger(ei(id->imageType));
		im.addInteger(int64_t(id->extent.width));
		im.addInteger(int64_t(id->extent.height));
		im.addInteger(int64_t(id->extent.depth));
		im.addInteger(int64_t(id->mipLevels.get()));
		im.addInteger(int64_t(id->arrayLayers.get()));
		im.addInteger(ei(id->samples));
		im.addInteger(ei(id->tiling));
		im.addInteger(ei(id->usage));
		im.addInteger(ei(id->type));
		im.addInteger(ei(id->hints));
		im.addInteger(ei(id->targetAccess));
		im.addInteger(ei(id->targetLayout));
		// Raw image data is not required by client -> null placeholder
		// im.addValue(bytesValue(id->data));
		im.addValue(DataValue());
		im.addInteger(int64_t(reg.share(id->image.get())));

		DataValue views(DataValue::Type::ARRAY);
		for (auto vd : id->views) {
			// [format, type, r, g, b, a, baseLayer, layerCount, id]
			DataValue vv(DataValue::Type::ARRAY);
			vv.addInteger(ei(vd->format));
			vv.addInteger(ei(vd->type));
			vv.addInteger(ei(vd->r));
			vv.addInteger(ei(vd->g));
			vv.addInteger(ei(vd->b));
			vv.addInteger(ei(vd->a));
			vv.addInteger(int64_t(vd->baseArrayLayer.get()));
			vv.addInteger(int64_t(vd->layerCount.get()));
			vv.addInteger(int64_t(reg.share(vd->view.get())));
			views.addValue(sp::move(vv));
		}
		im.addValue(sp::move(views));
		images.addValue(sp::move(im));
	}
	root.addValue(sp::move(images));
	return root;
}

static Rc<core::Resource> decodeResourceValue(const DataValue &root, ObjectFactory &factory) {
	core::Resource::Builder builder(at(root, 0).getString());
	auto pool = builder.getPool();

	for (auto &b : at(root, 1).getArray()) {
		core::BufferInfo bi;
		bi.flags = core::BufferFlags(at(b, 1).getInteger());
		bi.usage = core::BufferUsage(at(b, 2).getInteger());
		bi.type = core::PassType(at(b, 3).getInteger());
		bi.size = uint64_t(at(b, 4).getInteger());
		bi.persistent = at(b, 5).getBool();
		auto access = core::AccessType(at(b, 6).getInteger());
		auto data = bytesAt(b, 7).pdup(pool);
		auto id = uint64_t(at(b, 8).getInteger());

		core::BufferInfo biCopy = bi;
		auto bd = builder.addBufferByRef(at(b, 0).getString(), sp::move(bi), data,
				Rc<core::DataAtlas>(), access);
		if (bd) {
			const_cast<core::BufferData *>(bd)->buffer = factory.makeBuffer(id, biCopy);
		}
	}

	for (auto &im : at(root, 2).getArray()) {
		core::ImageInfo ii;
		ii.format = core::ImageFormat(at(im, 1).getInteger());
		ii.flags = core::ImageFlags(at(im, 2).getInteger());
		ii.imageType = core::ImageType(at(im, 3).getInteger());
		ii.extent = Extent3(uint32_t(at(im, 4).getInteger()), uint32_t(at(im, 5).getInteger()),
				uint32_t(at(im, 6).getInteger()));
		ii.mipLevels = core::MipLevels(uint32_t(at(im, 7).getInteger()));
		ii.arrayLayers = core::ArrayLayers(uint32_t(at(im, 8).getInteger()));
		ii.samples = core::SampleCount(at(im, 9).getInteger());
		ii.tiling = core::ImageTiling(at(im, 10).getInteger());
		ii.usage = core::ImageUsage(at(im, 11).getInteger());
		ii.type = core::PassType(at(im, 12).getInteger());
		ii.hints = core::ImageHints(at(im, 13).getInteger());
		auto access = core::AccessType(at(im, 14).getInteger());
		auto layout = core::AttachmentLayout(at(im, 15).getInteger());
		auto data = bytesAt(im, 16).pdup(pool);
		auto id = uint64_t(at(im, 17).getInteger());

		core::ImageInfoData iiData = ii;
		auto imd = builder.addBitmapImageByRef(at(im, 0).getString(), sp::move(ii), data, layout,
				access);
		if (imd) {
			auto mutImd = const_cast<core::ImageData *>(imd);
			mutImd->image = factory.makeImage(id, iiData);
			// Let material images resolve their owning ImageData back from the gAPI object id.
			factory.registerImageData(id, imd);

			for (auto &vv : at(im, 18).getArray()) {
				core::ImageViewInfo vi;
				vi.format = core::ImageFormat(at(vv, 0).getInteger());
				vi.type = core::ImageViewType(at(vv, 1).getInteger());
				vi.r = core::ComponentMapping(at(vv, 2).getInteger());
				vi.g = core::ComponentMapping(at(vv, 3).getInteger());
				vi.b = core::ComponentMapping(at(vv, 4).getInteger());
				vi.a = core::ComponentMapping(at(vv, 5).getInteger());
				vi.baseArrayLayer = core::BaseArrayLayer(uint32_t(at(vv, 6).getInteger()));
				vi.layerCount = core::ArrayLayers(uint32_t(at(vv, 7).getInteger()));
				auto viCopy = vi;
				auto vd = builder.addImageView(imd, sp::move(vi));
				if (vd) {
					const_cast<core::ImageViewData *>(vd)->view = factory.makeImageView(
							uint64_t(at(vv, 8).getInteger()), mutImd->image, viCopy);
				}
			}
		}
	}

	auto res = Rc<core::Resource>::create(sp::move(builder));
	if (res) {
		res->setCompiled(true);
	}
	return res;
}

Rc<core::Resource> QueueCodec::decodeResourceUpload(const Value &value, uint64_t budget,
		uint64_t &used) {
	used = 0;
	auto &images = value.getValue("images");
	auto name = value.getString("name");
	if (name.empty() || name.size() > 128 || !images.isArray() || images.size() == 0
			|| images.size() > 16) {
		return nullptr;
	}
	uint64_t total = 0;
	Set<String> keys;
	for (auto &image : images.asArray()) {
		auto width = image.getInteger("width"), height = image.getInteger("height");
		auto key = image.getString("key");
		if (width <= 0 || height <= 0 || width > 4'096 || height > 4'096 || key.empty()
				|| key.size() > 128 || !keys.emplace(key).second) {
			return nullptr;
		}
		auto size = uint64_t(width) * uint64_t(height) * 4;
		if (size > ResourceUploadMaxBytes - total || image.getBytes("pixels").size() != size) {
			return nullptr;
		}
		total += size;
	}
	if (total > budget) {
		return nullptr;
	}
	core::Resource::Builder builder(name);
	for (auto &image : images.asArray()) {
		core::ImageInfo info(core::ImageFormat::R8G8B8A8_UNORM, core::ImageUsage::Sampled);
		info.extent = Extent3(uint32_t(image.getInteger("width")),
				uint32_t(image.getInteger("height")), 1);
		if (image.getBool("opaque")) {
			info.hints |= core::ImageHints::Opaque;
		}
		if (!builder.addBitmapImage(image.getString("key"), sp::move(info),
					image.getBytes("pixels"))) {
			return nullptr;
		}
	}
	auto resource = Rc<core::Resource>::create(sp::move(builder));
	if (resource) {
		used = total;
	}
	return resource;
}

Bytes QueueCodec::encodeResource(const core::Resource &res, ObjectRegistry &registry) {
	return data::write(encodeResourceValue(res, registry), data::EncodeFormat::Cbor);
}

Rc<core::Resource> QueueCodec::decodeResource(BytesView bytes, ObjectFactory &factory) {
	auto root = data::read<mem_std::Interface>(bytes);
	if (!root.isArray()) {
		return nullptr;
	}
	return decodeResourceValue(root, factory);
}

Value serializeFrameConstraints(const core::FrameConstraints &c) {
	// Compact flat array (no per-field keys -> minimal CBOR/JSON footprint). Fixed field order:
	// [w, h, d, padTop, padRight, padBottom, padLeft, transform, density, surfaceDensity, frameInterval]
	Value v(Value::Type::ARRAY);
	v.addInteger(int64_t(c.extent.width));
	v.addInteger(int64_t(c.extent.height));
	v.addInteger(int64_t(c.extent.depth));
	v.addDouble(c.contentPadding.top);
	v.addDouble(c.contentPadding.right);
	v.addDouble(c.contentPadding.bottom);
	v.addDouble(c.contentPadding.left);
	v.addInteger(ei(c.transform));
	v.addDouble(c.density);
	v.addDouble(c.surfaceDensity);
	v.addInteger(int64_t(c.frameInterval));
	return v;
}

core::FrameConstraints deserializeFrameConstraints(const Value &v) {
	core::FrameConstraints c;
	if (!v.isArray()) {
		return c; // malformed: keep defaults
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> const Value & {
		static const Value nil;
		return i < arr.size() ? arr[i] : nil;
	};
	c.extent.width = uint32_t(at(0).getInteger());
	c.extent.height = uint32_t(at(1).getInteger());
	c.extent.depth = uint32_t(at(2).getInteger());
	c.contentPadding.top = float(at(3).getDouble());
	c.contentPadding.right = float(at(4).getDouble());
	c.contentPadding.bottom = float(at(5).getDouble());
	c.contentPadding.left = float(at(6).getDouble());
	c.transform = sprt::window::SurfaceTransformFlags(at(7).getInteger());
	c.density = float(at(8).getDouble());
	c.surfaceDensity = float(at(9).getDouble());
	c.frameInterval = uint64_t(at(10).getInteger());
	return c;
}

Value serializeWindowGeometry(const sprt::window::WindowGeometry &g) {
	// [x, y, width, height, hasPosition]
	Value v(Value::Type::ARRAY);
	v.addInteger(int64_t(g.rect.x));
	v.addInteger(int64_t(g.rect.y));
	v.addInteger(int64_t(g.rect.width));
	v.addInteger(int64_t(g.rect.height));
	v.addBool(g.hasPosition);
	return v;
}

sprt::window::WindowGeometry deserializeWindowGeometry(const Value &v) {
	sprt::window::WindowGeometry g;
	if (!v.isArray()) {
		return g; // malformed: keep defaults, which read as "unknown"
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> const Value & {
		static const Value nil;
		return i < arr.size() ? arr[i] : nil;
	};
	g.rect.x = int32_t(at(0).getInteger());
	g.rect.y = int32_t(at(1).getInteger());
	g.rect.width = int32_t(at(2).getInteger());
	g.rect.height = int32_t(at(3).getInteger());
	// Explicit flag: on Wayland and windowless backends "0,0" means unknown, not top-left.
	g.hasPosition = at(4).getBool();
	return g;
}

Value serializeFrameTiming(const core::FrameTimingInfo &t) {
	// [lastFrameInterval, avgFrameInterval, lastFrameTime, lastFenceFrameTime,
	//  lastTimestampFrameTime, lastFrameOrder]
	Value v(Value::Type::ARRAY);
	v.addInteger(int64_t(t.lastFrameInterval));
	v.addInteger(int64_t(t.avgFrameInterval));
	v.addInteger(int64_t(t.lastFrameTime));
	v.addInteger(int64_t(t.lastFenceFrameTime));
	v.addInteger(int64_t(t.lastTimestampFrameTime));
	v.addInteger(int64_t(t.lastFrameOrder));
	return v;
}

core::FrameTimingInfo deserializeFrameTiming(const Value &v) {
	core::FrameTimingInfo t;
	if (!v.isArray()) {
		return t;
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> uint64_t {
		return i < arr.size() ? uint64_t(arr[i].getInteger()) : uint64_t(0);
	};
	t.lastFrameInterval = at(0);
	t.avgFrameInterval = at(1);
	t.lastFrameTime = at(2);
	t.lastFenceFrameTime = at(3);
	t.lastTimestampFrameTime = at(4);
	// May be absent; `at` answers 0, meaning "not measured". Readers ignore extra trailing entries.
	t.lastFrameOrder = at(5);
	return t;
}

Value serializeDrawStat(const core::DrawStat &d) {
	Value v(Value::Type::ARRAY);
	v.addInteger(int64_t(d.vertexes));
	v.addInteger(int64_t(d.triangles));
	v.addInteger(int64_t(d.zPaths));
	v.addInteger(int64_t(d.drawCalls));
	v.addInteger(int64_t(d.cachedImages));
	v.addInteger(int64_t(d.cachedFramebuffers));
	v.addInteger(int64_t(d.cachedImageViews));
	v.addInteger(int64_t(d.materials));
	v.addInteger(int64_t(d.solidCmds));
	v.addInteger(int64_t(d.surfaceCmds));
	v.addInteger(int64_t(d.transparentCmds));
	v.addInteger(int64_t(d.shadowsCmds));
	v.addInteger(int64_t(d.vertexInputTime));
	v.addInteger(int64_t(d.pixelsTotal));
	v.addInteger(int64_t(d.pixelsFilled));
#if XL_FRAME_ACCOUNT
	v.addInteger(int64_t(d.deferredWorkTime));
	v.addInteger(int64_t(d.deferredWaitTime));
	v.addInteger(int64_t(d.deferredCount));
	v.addInteger(int64_t(d.deferredWaited));
	v.addInteger(int64_t(d.frameOrder));
	v.addInteger(int64_t(d.walkTime));
	v.addInteger(int64_t(d.bufferTime));
	v.addInteger(int64_t(d.writeTime));
	v.addInteger(int64_t(d.spanTime));
	v.addInteger(int64_t(d.uploadTime));
	v.addInteger(int64_t(d.damageTime));
	v.addInteger(int64_t(d.planTime));
	v.addInteger(int64_t(d.queueWaitTime));
	v.addInteger(int64_t(d.fillTime));
	// Appended: the wire is positional and a reader takes only the prefix it knows.
	v.addInteger(int64_t(d.dependencyWaitTime));
	v.addInteger(int64_t(d.dependencyCount));
	v.addInteger(int64_t(d.dependencyWaited));
#endif
	return v;
}

core::DrawStat deserializeDrawStat(const Value &v) {
	// Brace-initialized: most DrawStat members have no default initializer, and a short array must
	// decode to zeros.
	core::DrawStat d{};
	if (!v.isArray()) {
		return d;
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> uint64_t {
		return i < arr.size() ? uint64_t(arr[i].getInteger()) : uint64_t(0);
	};
	d.vertexes = uint32_t(at(0));
	d.triangles = uint32_t(at(1));
	d.zPaths = uint32_t(at(2));
	d.drawCalls = uint32_t(at(3));
	d.cachedImages = uint32_t(at(4));
	d.cachedFramebuffers = uint32_t(at(5));
	d.cachedImageViews = uint32_t(at(6));
	d.materials = uint32_t(at(7));
	d.solidCmds = uint32_t(at(8));
	d.surfaceCmds = uint32_t(at(9));
	d.transparentCmds = uint32_t(at(10));
	d.shadowsCmds = uint32_t(at(11));
	d.vertexInputTime = uint32_t(at(12));
	d.pixelsTotal = at(13);
	d.pixelsFilled = at(14);
#if XL_FRAME_ACCOUNT
	d.deferredWorkTime = at(15);
	d.deferredWaitTime = at(16);
	d.deferredCount = uint32_t(at(17));
	d.deferredWaited = uint32_t(at(18));
	d.frameOrder = at(19);
	d.walkTime = at(20);
	d.bufferTime = at(21);
	d.writeTime = at(22);
	d.spanTime = at(23);
	d.uploadTime = at(24);
	d.damageTime = at(25);
	d.planTime = at(26);
	d.queueWaitTime = at(27);
	d.fillTime = at(28);
	d.dependencyWaitTime = at(29);
	d.dependencyCount = uint32_t(at(30));
	d.dependencyWaited = uint32_t(at(31));
#endif
	return d;
}

namespace {

// UTF-16 payload <-> UTF-8 on the wire. The cursors that index it are NOT touched: they are UTF-16
// offsets on both sides, and the same characters yield the same UTF-16 sequence.
static void textToValue(Value &v, WideStringView str) {
	v.addString(string::toUtf8<Interface>(str));
}

static WideString textFromValue(const Value &v) {
	auto utf8 = StringView(v.getString());
	WideString ret;
	size_t size = sprt::unicode::getUtf16Length(utf8);
	ret.resize(size);
	sprt::unicode::toUtf16(ret.data(), ret.size(), utf8, &size);
	ret.resize(size);
	return ret;
}

static void cursorToValue(Value &v, const sprt::window::TextCursor &c) {
	v.addInteger(int64_t(c.start));
	v.addInteger(int64_t(c.length));
}

} // namespace

Value serializeTextInputOcclusion(uint64_t window, uint64_t serial,
		const core::TextInputOcclusion &coverage) {
	Value v;
	v.setInteger(int64_t(window), "w");
	v.setInteger(1, "v");
	v.setInteger(int64_t(serial), "serial");
	auto &rect = v.emplace("rect");
	for (auto n : {coverage.rect.origin.x, coverage.rect.origin.y, coverage.rect.size.width,
			 coverage.rect.size.height}) {
		rect.addDouble(n);
	}
	auto &insets = v.emplace("insets");
	for (auto n : {coverage.insets.top, coverage.insets.right, coverage.insets.bottom,
			 coverage.insets.left}) {
		insets.addDouble(n);
	}
	return v;
}

bool deserializeTextInputOcclusion(const Value &v, uint64_t &window, uint64_t &serial,
		core::TextInputOcclusion &coverage) {
	if (!v.isDictionary() || v.size() != 5) {
		return false;
	}
	for (auto key : {"w", "v", "serial"}) {
		if (!v.getValue(key).isInteger()) {
			return false;
		}
	}
	if (v.getInteger("v") != 1 || !v.getInteger("w") || !v.getInteger("serial")) {
		return false;
	}
	float n[8];
	size_t i = 0;
	for (auto key : {"rect", "insets"}) {
		auto &a = v.getValue(key);
		if (!a.isArray() || a.size() != 4) {
			return false;
		}
		for (auto &value : a.asArray()) {
			if (!value.isInteger() && !value.isDouble()) {
				return false;
			}
			auto d = value.getDouble();
			if (!(d >= 0 && d <= 1'000'000)) {
				return false;
			}
			n[i++] = float(d);
		}
	}
	window = uint64_t(v.getInteger("w"));
	serial = uint64_t(v.getInteger("serial"));
	coverage = {Rect(n[0], n[1], n[2], n[3]), Padding(n[4], n[5], n[6], n[7])};
	return true;
}

bool validateTextInputOcclusion(const core::TextInputOcclusion &v, Size2 content) {
	for (auto n :
			{v.rect.origin.x, v.rect.origin.y, v.rect.size.width, v.rect.size.height, v.insets.top,
				v.insets.right, v.insets.bottom, v.insets.left, content.width, content.height}) {
		if (!(n >= 0 && n <= 1'000'000)) {
			return false;
		}
	}
	return v.rect.origin.x + v.rect.size.width <= content.width
			&& v.rect.origin.y + v.rect.size.height <= content.height
			&& v.insets.top + v.insets.bottom <= content.height
			&& v.insets.left + v.insets.right <= content.width;
}

Value serializeTextInputHints(uint64_t window, uint64_t serial, const core::TextInputHints &hints) {
	Value v;
	v.setInteger(int64_t(window), "w");
	v.setInteger(1, "v");
	v.setInteger(int64_t(serial), "serial");
	v.setInteger(ei(hints.layout), "layout");
	v.setInteger(ei(hints.flags), "flags");
	v.setInteger(ei(hints.returnAction), "return");
	return v;
}

bool deserializeTextInputHints(const Value &v, uint64_t &window, uint64_t &serial,
		core::TextInputHints &hints) {
	if (!v.isDictionary() || v.size() != 6) {
		return false;
	}
	for (auto key : {"w", "v", "serial", "layout", "flags", "return"}) {
		if (!v.getValue(key).isInteger()) {
			return false;
		}
	}
	if (v.getInteger("v") != 1 || v.getInteger("w") == 0 || v.getInteger("serial") == 0
			|| v.getInteger("layout") < 0 || v.getInteger("layout") > 8 || v.getInteger("flags") < 0
			|| v.getInteger("flags") > 127 || v.getInteger("return") < 0
			|| v.getInteger("return") > 3) {
		return false;
	}
	// Addresses retain the uint64 bit pattern used by the existing window/request codecs.
	window = uint64_t(v.getInteger("w"));
	serial = uint64_t(v.getInteger("serial"));
	hints = core::TextInputHints{core::TextInputLayout(v.getInteger("layout")),
		core::TextInputHintFlags(v.getInteger("flags")),
		core::TextInputReturn(v.getInteger("return"))};
	return true;
}

Value serializeTextInputRequest(const core::TextInputRequest &r) {
	// [text, cursorStart, cursorLength, markedStart, markedLength, serial, type]
	Value v(Value::Type::ARRAY);
	textToValue(v, r.string ? WideStringView(r.string->string) : WideStringView());
	cursorToValue(v, r.cursor);
	cursorToValue(v, r.marked);
	v.addInteger(int64_t(r.serial));
	v.addInteger(ei(r.type));
	return v;
}

core::TextInputRequest deserializeTextInputRequest(const Value &v) {
	core::TextInputRequest r;
	if (!v.isArray()) {
		return r;
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> const Value & {
		static const Value nil;
		return i < arr.size() ? arr[i] : nil;
	};
	// A fresh buffer per request: TextInputString is never shared identity, so only the characters
	// have to survive the trip.
	r.string = Rc<sprt::window::TextInputString>::alloc();
	r.string->string = textFromValue(at(0));
	r.cursor = core::TextCursor(uint32_t(at(1).getInteger()), uint32_t(at(2).getInteger()));
	r.marked = core::TextCursor(uint32_t(at(3).getInteger()), uint32_t(at(4).getInteger()));
	r.serial = uint64_t(at(5).getInteger());
	r.type = sprt::window::TextInputType(at(6).getInteger());
	return r;
}

Value serializeTextInputState(const core::TextInputState &st) {
	// The request's fields, plus the two the processor owns: whether input is on, and where
	// composition stands.
	Value v = serializeTextInputRequest(st.getRequest());
	v.addBool(st.enabled);
	v.addInteger(ei(st.compose));
	return v;
}

core::TextInputState deserializeTextInputState(const Value &v) {
	auto st = deserializeTextInputRequest(v).getState();
	if (v.isArray()) {
		// getState() does not carry these across (see SPRuntimeInput.cc) -- they are the
		// processor's, not the request's, so they are read back explicitly.
		st.enabled = v.getBool(7);
		st.compose = sprt::window::InputKeyComposeState(v.getInteger(8));
	}
	return st;
}

Value serializeTextInputCommand(const core::TextInputCommand &c) {
	// [op, text, replacementStart, replacementLength, markedStart, markedLength, compose]
	Value v(Value::Type::ARRAY);
	v.addInteger(ei(c.op));
	textToValue(v, WideStringView(c.text));
	cursorToValue(v, c.replacement);
	cursorToValue(v, c.marked);
	v.addInteger(ei(c.compose));
	return v;
}

core::TextInputCommand deserializeTextInputCommand(const Value &v) {
	core::TextInputCommand c;
	if (!v.isArray()) {
		return c;
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> const Value & {
		static const Value nil;
		return i < arr.size() ? arr[i] : nil;
	};
	c.op = sprt::window::TextInputCommandOp(at(0).getInteger());
	c.text = textFromValue(at(1));
	// InvalidCursor ({Max<uint32_t>, 0}) is the default for both ranges and travels as those
	// numbers -- it means "no range given", which is not the same as an empty range at 0.
	c.replacement = core::TextCursor(uint32_t(at(2).getInteger()), uint32_t(at(3).getInteger()));
	c.marked = core::TextCursor(uint32_t(at(4).getInteger()), uint32_t(at(5).getInteger()));
	c.compose = sprt::window::InputKeyComposeState(at(6).getInteger());
	return c;
}

// --- WindowInfo / SwapchainConfig codecs (same compact flat-array style) ----

Value serializeFullscreenInfo(const sprt::window::FullscreenInfo &f) {
	// [monitorName, edidVendorId, edidModel, edidSerial, modeW, modeH, modeRate, modeScale, flags]
	// EdidInfo::vendor is a derived lookup cache (from vendorId) -> not serialized.
	Value v(Value::Type::ARRAY);
	v.addString(StringView(f.id.name));
	v.addString(StringView(f.id.edid.vendorId));
	v.addString(StringView(f.id.edid.model));
	v.addString(StringView(f.id.edid.serial));
	v.addInteger(int64_t(f.mode.width));
	v.addInteger(int64_t(f.mode.height));
	v.addInteger(int64_t(f.mode.rate));
	v.addDouble(f.mode.scale);
	v.addInteger(ei(f.flags));
	return v;
}

sprt::window::FullscreenInfo deserializeFullscreenInfo(const Value &v) {
	sprt::window::FullscreenInfo f;
	if (!v.isArray()) {
		return f;
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> const Value & {
		static const Value nil;
		return i < arr.size() ? arr[i] : nil;
	};
	f.id.name = StringView(at(0).getString()).str<sprt::window::String>();
	f.id.edid.vendorId = StringView(at(1).getString()).str<sprt::window::String>();
	f.id.edid.model = StringView(at(2).getString()).str<sprt::window::String>();
	f.id.edid.serial = StringView(at(3).getString()).str<sprt::window::String>();
	f.mode.width = uint32_t(at(4).getInteger());
	f.mode.height = uint32_t(at(5).getInteger());
	f.mode.rate = uint32_t(at(6).getInteger());
	f.mode.scale = float(at(7).getDouble());
	f.flags = sprt::window::FullscreenFlags(at(8).getInteger());
	return f;
}

Value serializeWindowInfo(const sprt::window::WindowInfo &c) {
	// Compact flat array (small CBOR/JSON footprint). Fixed field order:
	// [id, title, rectX, rectY, rectW, rectH, density, flags, fullscreen[], preferredPresentMode,
	//  imageFormat, colorSpace, capabilities, state, decoTop, decoRight, decoBottom, decoLeft]
	Value v(Value::Type::ARRAY);
	v.addString(StringView(c.id));
	v.addString(StringView(c.title));
	v.addInteger(int64_t(c.rect.x));
	v.addInteger(int64_t(c.rect.y));
	v.addInteger(int64_t(c.rect.width));
	v.addInteger(int64_t(c.rect.height));
	v.addDouble(c.density);
	v.addInteger(ei(c.flags));
	v.addValue(serializeFullscreenInfo(c.fullscreen));
	v.addInteger(ei(c.preferredPresentMode));
	v.addInteger(ei(c.imageFormat));
	v.addInteger(ei(c.colorSpace));
	v.addInteger(ei(c.capabilities));
	v.addInteger(ei(c.state));
	v.addDouble(c.decorationInsets.top);
	v.addDouble(c.decorationInsets.right);
	v.addDouble(c.decorationInsets.bottom);
	v.addDouble(c.decorationInsets.left);
	return v;
}

Rc<sprt::window::WindowInfo> deserializeWindowInfo(const Value &v) {
	auto info = Rc<sprt::window::WindowInfo>::alloc();
	if (!v.isArray()) {
		return info; // malformed: default-constructed WindowInfo
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> const Value & {
		static const Value nil;
		return i < arr.size() ? arr[i] : nil;
	};
	info->id = StringView(at(0).getString()).str<sprt::window::String>();
	info->title = StringView(at(1).getString()).str<sprt::window::String>();
	info->rect.x = int32_t(at(2).getInteger());
	info->rect.y = int32_t(at(3).getInteger());
	info->rect.width = uint32_t(at(4).getInteger());
	info->rect.height = uint32_t(at(5).getInteger());
	info->density = float(at(6).getDouble());
	info->flags = sprt::window::WindowCreationFlags(at(7).getInteger());
	info->fullscreen = deserializeFullscreenInfo(at(8));
	info->preferredPresentMode = sprt::window::PresentMode(at(9).getInteger());
	info->imageFormat = sprt::window::ImageFormat(at(10).getInteger());
	info->colorSpace = sprt::window::ColorSpace(at(11).getInteger());
	info->capabilities = sprt::window::WindowCapabilities(uint64_t(at(12).getInteger()));
	info->state = sprt::window::WindowState(uint64_t(at(13).getInteger()));
	info->decorationInsets.top = float(at(14).getDouble());
	info->decorationInsets.right = float(at(15).getDouble());
	info->decorationInsets.bottom = float(at(16).getDouble());
	info->decorationInsets.left = float(at(17).getDouble());
	return info;
}

Value serializeWindowRequest(const sprt::window::WindowInfo &c) {
	Value v;
	v.setString(StringView(c.id), "id");
	v.setString(StringView(c.title), "title");
	v.setInteger(int64_t(c.rect.x), "x");
	v.setInteger(int64_t(c.rect.y), "y");
	v.setInteger(int64_t(c.rect.width), "w");
	v.setInteger(int64_t(c.rect.height), "h");
	v.setInteger(int64_t(c.minExtent.width), "minW");
	v.setInteger(int64_t(c.minExtent.height), "minH");
	v.setInteger(int64_t(c.maxExtent.width), "maxW");
	v.setInteger(int64_t(c.maxExtent.height), "maxH");
	v.setDouble(c.density, "density");
	v.setInteger(ei(c.flags), "flags");
	v.setInteger(ei(c.type), "type");
	return v;
}

Rc<sprt::window::WindowInfo> deserializeWindowRequest(const Value &v) {
	// Absent means "not requested", so every field keeps the default a locally created window would
	// have had; a malformed payload is a request for a default window, not for a window of zeros.
	auto info = Rc<sprt::window::WindowInfo>::alloc();
	if (!v.isDictionary()) {
		return info;
	}
	auto take = [&](StringView key, auto &target, auto convert) {
		if (v.hasValue(key)) {
			target = convert(v.getValue(key));
		}
	};
	auto asInt = [](const Value &n) { return n.getInteger(); };
	auto asDouble = [](const Value &n) { return n.getDouble(); };

	if (v.isString("id")) {
		info->id = StringView(v.getString("id")).str<sprt::window::String>();
	}
	if (v.isString("title")) {
		info->title = StringView(v.getString("title")).str<sprt::window::String>();
	}
	take("x", info->rect.x, [&](const Value &n) { return int32_t(asInt(n)); });
	take("y", info->rect.y, [&](const Value &n) { return int32_t(asInt(n)); });
	take("w", info->rect.width, [&](const Value &n) { return uint32_t(asInt(n)); });
	take("h", info->rect.height, [&](const Value &n) { return uint32_t(asInt(n)); });
	take("minW", info->minExtent.width, [&](const Value &n) { return uint32_t(asInt(n)); });
	take("minH", info->minExtent.height, [&](const Value &n) { return uint32_t(asInt(n)); });
	take("maxW", info->maxExtent.width, [&](const Value &n) { return uint32_t(asInt(n)); });
	take("maxH", info->maxExtent.height, [&](const Value &n) { return uint32_t(asInt(n)); });
	take("density", info->density, [&](const Value &n) { return float(asDouble(n)); });
	take("flags", info->flags,
			[&](const Value &n) { return sprt::window::WindowCreationFlags(asInt(n)); });
	take("type", info->type, [&](const Value &n) { return sprt::window::WindowType(asInt(n)); });
	return info;
}

Value serializeSwapchainConfig(const core::SwapchainConfig &c) {
	// Compact flat array. Fixed field order:
	// [presentMode, presentModeFast, imageFormat, colorSpace, alpha, transform, imageCount,
	//  extentW, extentH, clipped, transfer, liveResize, fullscreenMode, transferSrc]
	// fullscreenHandle is a raw void* (server-local) -> not serialized.
	Value v(Value::Type::ARRAY);
	v.addInteger(ei(c.presentMode));
	v.addInteger(ei(c.presentModeFast));
	v.addInteger(ei(c.imageFormat));
	v.addInteger(ei(c.colorSpace));
	v.addInteger(ei(c.alpha));
	v.addInteger(ei(c.transform));
	v.addInteger(int64_t(c.imageCount));
	v.addInteger(int64_t(c.extent.width));
	v.addInteger(int64_t(c.extent.height));
	v.addBool(c.clipped);
	v.addBool(c.transfer);
	v.addBool(c.liveResize);
	v.addInteger(ei(c.fullscreenMode));
	// Appended rather than inserted: an older peer simply does not send it, and at() answers with
	// the default for a slot that is not there.
	v.addBool(c.transferSrc);
	return v;
}

core::SwapchainConfig deserializeSwapchainConfig(const Value &v) {
	core::SwapchainConfig c;
	if (!v.isArray()) {
		return c; // malformed: keep defaults
	}
	auto &arr = v.getArray();
	auto at = [&](size_t i) -> const Value & {
		static const Value nil;
		return i < arr.size() ? arr[i] : nil;
	};
	c.presentMode = sprt::window::PresentMode(at(0).getInteger());
	c.presentModeFast = sprt::window::PresentMode(at(1).getInteger());
	c.imageFormat = sprt::window::ImageFormat(at(2).getInteger());
	c.colorSpace = sprt::window::ColorSpace(at(3).getInteger());
	c.alpha = sprt::window::CompositeAlphaFlags(at(4).getInteger());
	c.transform = sprt::window::SurfaceTransformFlags(at(5).getInteger());
	c.imageCount = uint32_t(at(6).getInteger());
	c.extent.width = uint32_t(at(7).getInteger());
	c.extent.height = uint32_t(at(8).getInteger());
	c.clipped = at(9).getBool();
	c.transfer = at(10).getBool();
	c.liveResize = at(11).getBool();
	c.fullscreenMode = sprt::window::FullScreenExclusiveMode(at(12).getInteger());
	c.transferSrc = at(13).getBool();
	return c;
}

bool splitRawImageUpload(BytesView payload, ImageUpload &out, BytesView &trace, bool traced) {
	out = {};
	trace = {};
	if (payload.size() < RawImageHeaderSize) { return false; }
	BytesViewNetwork data(payload.data(), payload.size());
	auto window = data.readUnsigned64();
	auto image = data.readUnsigned64();
	auto width = data.readUnsigned32();
	auto height = data.readUnsigned32();
	auto pixelBytes = uint64_t(width) * height;
	if (!window || !image || !width || !height || width > 4'096 || height > 4'096
			|| pixelBytes > QueueCodec::ResourceUploadMaxBytes / 4) {
		return false;
	}
	pixelBytes *= 4;
	if (data.size() < pixelBytes) { return false; }
	const auto traceBytes = data.size() - pixelBytes;
	if (traced ? (!traceBytes || traceBytes > RawImageTraceMaxBytes) : traceBytes != 0) { return false; }
	out = {window, image, width, height, BytesView(data.data(), size_t(pixelBytes))};
	trace = BytesView(data.data() + pixelBytes, size_t(traceBytes));
	return true;
}

bool decodeImageUpload(const Value &v, ImageUpload &out, bool create) {
	out = ImageUpload();
	if (!v.isDictionary() || !v.isInteger("window") || v.getInteger("window") <= 0
			|| !v.isInteger("width") || !v.isInteger("height") || !v.isBytes("pixels")) {
		return false;
	}
	auto w = v.getInteger("width");
	auto h = v.getInteger("height");
	if (w <= 0 || h <= 0 || w > 4096 || h > 4096
			|| uint64_t(w) * uint64_t(h) * 4 > QueueCodec::ResourceUploadMaxBytes
			|| v.getBytes("pixels").size() != uint64_t(w) * uint64_t(h) * 4
			|| (!create && (!v.isInteger("image") || v.getInteger("image") <= 0))) {
		return false;
	}
	out.window = uint64_t(v.getInteger("window"));
	out.image = uint64_t(v.getInteger("image"));
	out.width = uint32_t(w);
	out.height = uint32_t(h);
	out.pixels = v.getBytes("pixels");
	return true;
}

// CompileMaterials sends a wire index that the server resolves to a local image.
Value serializeMaterialImage(const core::MaterialImage &mi) {
	Value v;
	v.setInteger(int64_t(mi.image && mi.image->image ? mi.image->image->getIndex() : 0), "i");
	v.setInteger(int64_t(mi.sampler), "s");
	v.setInteger(int64_t(mi.set), "set");
	v.setInteger(int64_t(mi.descriptor), "d");
	v.setValue(imageViewInfoToValue(mi.info), "vi");
	return v;
}

core::MaterialImage deserializeMaterialImage(const Value &v, uint64_t &outImageId) {
	outImageId = uint64_t(v.getInteger("i"));
	core::MaterialImage mi;
	mi.sampler = uint16_t(v.getInteger("s"));
	mi.set = uint32_t(v.getInteger("set"));
	mi.descriptor = uint32_t(v.getInteger("d"));
	mi.info = valueToImageViewInfo(v.getValue("vi"));
	return mi;
}

// --- Queue codec: node tables ----------------------------------------------

template <typename T>
struct NodeTable {
	Vector<const T *> items;
	Map<const void *, uint32_t> index;

	// register, returns true if newly inserted
	bool add(const T *p) {
		if (!p) {
			return false;
		}
		if (index.find((const void *)p) != index.end()) {
			return false;
		}
		index.emplace((const void *)p, uint32_t(items.size()));
		items.emplace_back(p);
		return true;
	}
	int64_t ref(const T *p) const {
		if (!p) {
			return -1;
		}
		auto it = index.find((const void *)p);
		return (it != index.end()) ? int64_t(it->second) : -1;
	}
	size_t size() const { return items.size(); }
};

namespace {

using namespace core;

struct QueueEncoder {
	ObjectRegistry &reg;

	NodeTable<ProgramData> programs;
	NodeTable<GraphicPipelineData> graphicPipelines;
	NodeTable<ComputePipelineData> computePipelines;
	NodeTable<PipelineFamilyData> pipelineFamilies;
	NodeTable<TextureSetLayoutData> textureSets;
	NodeTable<AttachmentData> attachments;
	NodeTable<AttachmentPassData> attachmentPasses;
	NodeTable<AttachmentSubpassData> attachmentSubpasses;
	NodeTable<SubpassData> subpasses;
	NodeTable<PipelineLayoutData> pipelineLayouts;
	NodeTable<DescriptorSetData> descriptorSets;
	NodeTable<PipelineDescriptor> descriptors;
	NodeTable<QueuePassData> passes;

	QueueEncoder(ObjectRegistry &r) : reg(r) { }

	// --- collection (closure over the whole graph) ---
	void collectProgram(const ProgramData *p) { programs.add(p); }

	void collectTextureSetLayout(const TextureSetLayoutData *t) {
		if (textureSets.add(t)) {
			for (auto l : t->bindingLayouts) { collectPipelineLayout(l); }
		}
	}

	void collectDescriptor(const PipelineDescriptor *d) {
		if (descriptors.add(d)) {
			collectAttachmentPass(d->attachment);
			collectDescriptorSet(d->set);
		}
	}

	void collectDescriptorSet(const DescriptorSetData *s) {
		if (descriptorSets.add(s)) {
			collectPipelineLayout(s->layout);
			for (auto d : s->descriptors) { collectDescriptor(d); }
		}
	}

	void collectPipelineFamily(const PipelineFamilyData *f) {
		// The family's pipelines and its owning layout are collected through the layout itself; the
		// family node only needs an entry in the table so layouts/pipelines can reference it.
		if (f) {
			pipelineFamilies.add(f);
		}
	}

	void collectPipelineLayout(const PipelineLayoutData *l) {
		if (pipelineLayouts.add(l)) {
			collectPass(l->pass);
			collectTextureSetLayout(l->textureSetLayout);
			for (auto s : l->sets) { collectDescriptorSet(s); }
			for (auto p : l->graphicPipelines) { collectGraphicPipeline(p); }
			for (auto p : l->computePipelines) { collectComputePipeline(p); }
			collectPipelineFamily(l->defaultFamily);
			for (auto f : l->families) { collectPipelineFamily(f); }
		}
	}

	void collectGraphicPipeline(const GraphicPipelineData *p) {
		if (graphicPipelines.add(p)) {
			collectSubpass(p->subpass);
			collectPipelineLayout(p->layout);
			for (auto &s : p->shaders) { collectProgram(s.data); }
		}
	}

	void collectComputePipeline(const ComputePipelineData *p) {
		if (computePipelines.add(p)) {
			collectSubpass(p->subpass);
			collectPipelineLayout(p->layout);
			collectProgram(p->shader.data);
		}
	}

	void collectAttachmentSubpass(const AttachmentSubpassData *a) {
		if (attachmentSubpasses.add(a)) {
			collectAttachmentPass(a->pass);
			collectSubpass(a->subpass);
		}
	}

	void collectSubpass(const SubpassData *s) {
		if (subpasses.add(s)) {
			collectPass(s->pass);
			for (auto p : s->graphicPipelines) { collectGraphicPipeline(p); }
			for (auto p : s->computePipelines) { collectComputePipeline(p); }
			for (auto a : s->inputImages) { collectAttachmentSubpass(a); }
			for (auto a : s->outputImages) { collectAttachmentSubpass(a); }
			for (auto a : s->resolveImages) { collectAttachmentSubpass(a); }
			collectAttachmentSubpass(s->depthStencil);
		}
	}

	void collectAttachmentPass(const AttachmentPassData *a) {
		if (attachmentPasses.add(a)) {
			collectAttachment(a->attachment);
			collectPass(a->pass);
			for (auto d : a->descriptors) { collectDescriptor(d); }
			for (auto s : a->subpasses) { collectAttachmentSubpass(s); }
		}
	}

	void collectAttachment(const AttachmentData *a) {
		if (attachments.add(a)) {
			for (auto p : a->passes) { collectAttachmentPass(p); }
		}
	}

	void collectPass(const QueuePassData *p) {
		if (passes.add(p)) {
			for (auto a : p->attachments) { collectAttachmentPass(a); }
			for (auto s : p->subpasses) { collectSubpass(s); }
			for (auto l : p->pipelineLayouts) { collectPipelineLayout(l); }
		}
	}

	// --- emit ---
	template <typename Table>
	static DataValue refArray(const Table &tbl, const auto &vec) {
		DataValue arr(DataValue::Type::ARRAY);
		for (auto p : vec) { arr.addInteger(tbl.ref(p)); }
		return arr;
	}

	// Every node is a compact flat array with a fixed field order; the order is documented
	// in a comment at the head of each emitter and mirrored by the decode loops below.

	DataValue emitProgram(const ProgramData *p) {
		// [key, stage, data, id]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(p->key);
		v.addInteger(ei(p->stage));
		// Raw shader data is not required by client -> null placeholder
		// v.addValue(bytesValue(BytesView(reinterpret_cast<const uint8_t *>(p->data.data()),
		//		p->data.size() * sizeof(uint32_t))));
		v.addValue(DataValue());
		v.addInteger(int64_t(reg.share(p->program.get())));
		return v;
	}

	DataValue emitGraphicPipeline(const GraphicPipelineData *p) {
		// [key, dynamicState, material, subpass, layout, shaders[], id, family]
		// `blend` stays on the server: a client compiles no pipelines, it only matches `material`.
		DataValue v(DataValue::Type::ARRAY);
		v.addString(p->key);
		v.addInteger(ei(p->dynamicState));
		v.addValue(bytesValue(BytesView(reinterpret_cast<const uint8_t *>(&p->material),
				sizeof(PipelineMaterialInfo))));
		v.addInteger(subpasses.ref(p->subpass));
		v.addInteger(pipelineLayouts.ref(p->layout));
		DataValue shaders(DataValue::Type::ARRAY);
		for (auto &s : p->shaders) { shaders.addInteger(programs.ref(s.data)); }
		v.addValue(sp::move(shaders));
		v.addInteger(int64_t(reg.share(p->pipeline.get())));
		v.addInteger(pipelineFamilies.ref(static_cast<const PipelineFamilyData *>(p->family)));
		return v;
	}

	DataValue emitComputePipeline(const ComputePipelineData *p) {
		// [key, subpass, layout, shader, id, lx, ly, lz, family]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(p->key);
		v.addInteger(subpasses.ref(p->subpass));
		v.addInteger(pipelineLayouts.ref(p->layout));
		v.addInteger(programs.ref(p->shader.data));
		v.addInteger(int64_t(reg.share(p->pipeline.get())));
		uint32_t lx = 0, ly = 0, lz = 0;
		if (p->pipeline) {
			lx = p->pipeline->getLocalX();
			ly = p->pipeline->getLocalY();
			lz = p->pipeline->getLocalZ();
		}
		v.addInteger(int64_t(lx));
		v.addInteger(int64_t(ly));
		v.addInteger(int64_t(lz));
		v.addInteger(pipelineFamilies.ref(static_cast<const PipelineFamilyData *>(p->family)));
		return v;
	}

	DataValue emitPipelineFamily(const PipelineFamilyData *f) {
		// [key, layout, graphicPipelines[], computePipelines[]]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(f->key);
		v.addInteger(pipelineLayouts.ref(f->layout));
		v.addValue(refArray(graphicPipelines, f->graphicPipelines));
		v.addValue(refArray(computePipelines, f->computePipelines));
		return v;
	}

	DataValue emitTextureSetLayout(const TextureSetLayoutData *t) {
		// [key, imageCount, imageCountIndexed, bufferCount, bufferCountIndexed, samplers[], id,
		//  bindingLayouts[]]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(t->key);
		v.addInteger(int64_t(t->imageCount));
		v.addInteger(int64_t(t->imageCountIndexed));
		v.addInteger(int64_t(t->bufferCount));
		v.addInteger(int64_t(t->bufferCountIndexed));
		DataValue samplers(DataValue::Type::ARRAY);
		for (auto &s : t->samplers) { samplers.addValue(samplerToValue(s)); }
		v.addValue(sp::move(samplers));
		v.addInteger(int64_t(reg.share(t->layout.get())));
		v.addValue(refArray(pipelineLayouts, t->bindingLayouts));
		return v;
	}

	DataValue emitAttachment(const AttachmentData *a) {
		// [key, aid, ops, type, usage, outputState, transient, passes[]]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(a->key);
		v.addInteger(int64_t(a->id));
		v.addInteger(ei(a->ops));
		v.addInteger(ei(a->type));
		v.addInteger(ei(a->usage));
		v.addInteger(ei(a->outputState));
		v.addBool(a->transient);
		v.addValue(refArray(attachmentPasses, a->passes));
		return v;
	}

	DataValue emitAttachmentPass(const AttachmentPassData *a) {
		// [key, attachment, pass, index, ops, initialLayout, finalLayout, loadOp, storeOp,
		//  stencilLoadOp, stencilStoreOp, colorMode, dependency, descriptors[], subpasses[]]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(a->key);
		v.addInteger(attachments.ref(a->attachment));
		v.addInteger(passes.ref(a->pass));
		v.addInteger(int64_t(a->index));
		v.addInteger(ei(a->ops));
		v.addInteger(ei(a->initialLayout));
		v.addInteger(ei(a->finalLayout));
		v.addInteger(ei(a->loadOp));
		v.addInteger(ei(a->storeOp));
		v.addInteger(ei(a->stencilLoadOp));
		v.addInteger(ei(a->stencilStoreOp));
		v.addInteger(int64_t(a->colorMode.toInt()));
		v.addValue(depToValue(a->dependency));
		v.addValue(refArray(descriptors, a->descriptors));
		v.addValue(refArray(attachmentSubpasses, a->subpasses));
		return v;
	}

	DataValue emitAttachmentSubpass(const AttachmentSubpassData *a) {
		// [key, pass, subpass, layout, usage, ops, dependency, blend]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(a->key);
		v.addInteger(attachmentPasses.ref(a->pass));
		v.addInteger(subpasses.ref(a->subpass));
		v.addInteger(ei(a->layout));
		v.addInteger(ei(a->usage));
		v.addInteger(ei(a->ops));
		v.addValue(depToValue(a->dependency));
		v.addInteger(int64_t(reinterpret_cast<const uint32_t &>(a->blendInfo)));
		return v;
	}

	DataValue emitSubpass(const SubpassData *s) {
		// [key, pass, index, graphicPipelines[], computePipelines[], inputImages[],
		//  outputImages[], resolveImages[], depthStencil, preserve[]]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(s->key);
		v.addInteger(passes.ref(s->pass));
		v.addInteger(int64_t(s->index));
		v.addValue(refArray(graphicPipelines, s->graphicPipelines));
		v.addValue(refArray(computePipelines, s->computePipelines));
		v.addValue(refArray(attachmentSubpasses, s->inputImages));
		v.addValue(refArray(attachmentSubpasses, s->outputImages));
		v.addValue(refArray(attachmentSubpasses, s->resolveImages));
		v.addInteger(attachmentSubpasses.ref(s->depthStencil));
		DataValue preserve(DataValue::Type::ARRAY);
		for (auto p : s->preserve) { preserve.addInteger(int64_t(p)); }
		v.addValue(sp::move(preserve));
		return v;
	}

	DataValue emitPipelineLayout(const PipelineLayoutData *l) {
		// [key, pass, index, textureSetLayout, sets[], graphicPipelines[], computePipelines[],
		//  defaultFamily, families[]]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(l->key);
		v.addInteger(passes.ref(l->pass));
		v.addInteger(int64_t(l->index));
		v.addInteger(textureSets.ref(l->textureSetLayout));
		v.addValue(refArray(descriptorSets, l->sets));
		v.addValue(refArray(graphicPipelines, l->graphicPipelines));
		v.addValue(refArray(computePipelines, l->computePipelines));
		v.addInteger(pipelineFamilies.ref(l->defaultFamily));
		v.addValue(refArray(pipelineFamilies, l->families));
		return v;
	}

	DataValue emitDescriptorSet(const DescriptorSetData *s) {
		// [key, layout, index, descriptors[]]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(s->key);
		v.addInteger(pipelineLayouts.ref(s->layout));
		v.addInteger(int64_t(s->index));
		v.addValue(refArray(descriptors, s->descriptors));
		return v;
	}

	DataValue emitDescriptor(const PipelineDescriptor *d) {
		// [key, set, attachment, type, stages, layout, count, index, requestFlags, deviceFlags]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(d->key);
		v.addInteger(descriptorSets.ref(d->set));
		v.addInteger(attachmentPasses.ref(d->attachment));
		v.addInteger(ei(d->type));
		v.addInteger(ei(d->stages));
		v.addInteger(ei(d->layout));
		v.addInteger(int64_t(d->count));
		v.addInteger(int64_t(d->index));
		v.addInteger(ei(d->requestFlags));
		v.addInteger(ei(d->deviceFlags));
		return v;
	}

	DataValue emitPass(const QueuePassData *p) {
		// [key, type, ordering, hasUpdateAfterBind, acquireTimestamps, attachments[],
		//  subpasses[], pipelineLayouts[], dependencies[], id, implIndex]
		DataValue v(DataValue::Type::ARRAY);
		v.addString(p->key);
		v.addInteger(ei(p->type));
		v.addInteger(int64_t(p->ordering.get()));
		v.addBool(p->hasUpdateAfterBind);
		v.addInteger(int64_t(p->acquireTimestamps));
		v.addValue(refArray(attachmentPasses, p->attachments));
		v.addValue(refArray(subpasses, p->subpasses));
		v.addValue(refArray(pipelineLayouts, p->pipelineLayouts));
		DataValue deps(DataValue::Type::ARRAY);
		for (auto &d : p->dependencies) {
			// [srcSubpass, srcStage, srcAccess, dstSubpass, dstStage, dstAccess, byRegion]
			DataValue dv(DataValue::Type::ARRAY);
			dv.addInteger(int64_t(d.srcSubpass));
			dv.addInteger(ei(d.srcStage));
			dv.addInteger(ei(d.srcAccess));
			dv.addInteger(int64_t(d.dstSubpass));
			dv.addInteger(ei(d.dstStage));
			dv.addInteger(ei(d.dstAccess));
			dv.addBool(d.byRegion);
			deps.addValue(sp::move(dv));
		}
		v.addValue(sp::move(deps));
		v.addInteger(int64_t(reg.share(p->impl.get())));
		v.addInteger(int64_t(p->impl ? p->impl->getIndex() : 0));
		return v;
	}

	template <typename Table, typename Emit>
	static DataValue emitTable(const Table &tbl, Emit &&emit) {
		DataValue arr(DataValue::Type::ARRAY);
		for (auto p : tbl.items) { arr.addValue(emit(p)); }
		return arr;
	}
};

} // namespace

// --- Material codec --------------------------------------------------------
//
// Encoded from the `materials` argument only (the live MaterialSet snapshots the server chose to
// share), never re-derived from the queue graph. Each material set references its owning attachment
// and its target texture-set layout by node-table index; gAPI objects (image/view/buffer) become
// server ids via the registry, resolved back to thin handles on decode. NOT mirrored: the per-image
// `dynamic` instance, the material atlas/owned-data and opaque user `_data`, and the per-layout
// gAPI TextureSet (the client mirror has no texture-set handle).

static DataValue encodeMaterialImage(const core::MaterialImage &mi, ObjectRegistry &reg) {
	// [imageId, viewId, sampler, set, descriptor, info]
	DataValue v(DataValue::Type::ARRAY);
	v.addInteger(int64_t(reg.share(mi.image ? mi.image->image.get() : nullptr)));
	v.addInteger(int64_t(reg.share(mi.view.get())));
	v.addInteger(int64_t(mi.sampler));
	v.addInteger(int64_t(mi.set));
	v.addInteger(int64_t(mi.descriptor));
	v.addValue(imageViewInfoToValue(mi.info));
	return v;
}

static DataValue encodeMaterial(const core::Material *m, ObjectRegistry &reg) {
	// [id, layoutIndex, pipelineKey, bufferId, images[]]
	// Pipelines are referenced by key (not node index) so the same material encoding works both
	// embedded in a queue blob and standalone in a material update against an existing mirror.
	DataValue v(DataValue::Type::ARRAY);
	v.addInteger(int64_t(m->getId()));
	v.addInteger(int64_t(m->getLayoutIndex()));
	v.addString(m->getPipeline() ? StringView(m->getPipeline()->key) : StringView());
	v.addInteger(int64_t(reg.share(m->getBuffer())));
	DataValue images(DataValue::Type::ARRAY);
	for (auto &mi : m->getImages()) { images.addValue(encodeMaterialImage(mi, reg)); }
	v.addValue(sp::move(images));
	return v;
}

static DataValue encodeMaterialLayout(const core::MaterialLayout &l, ObjectRegistry &reg) {
	// [usedImageSlots, slots[]]; slot = [viewId, refCount]
	DataValue v(DataValue::Type::ARRAY);
	v.addInteger(int64_t(l.usedImageSlots));
	DataValue slots(DataValue::Type::ARRAY);
	for (auto &s : l.imageSlots) {
		DataValue sv(DataValue::Type::ARRAY);
		sv.addInteger(int64_t(reg.share(s.image.get())));
		sv.addInteger(int64_t(s.refCount));
		slots.addValue(sp::move(sv));
	}
	v.addValue(sp::move(slots));
	return v;
}

static DataValue encodeMaterialSet(const core::MaterialAttachment *att, core::MaterialSet *set,
		const QueueEncoder &enc, ObjectRegistry &reg) {
	// [owner, targetLayout, imagesInSet, generation, materials[], layouts[], updated[], predefined[]]
	DataValue v(DataValue::Type::ARRAY);
	v.addInteger(enc.attachments.ref(att->getData()));
	v.addInteger(enc.textureSets.ref(att->getTargetLayout()));
	v.addInteger(int64_t(set->getImagesInSet()));
	v.addInteger(int64_t(set->getGeneration()));

	DataValue mats(DataValue::Type::ARRAY);
	for (auto &it : set->getMaterials()) { mats.addValue(encodeMaterial(it.second.get(), reg)); }
	v.addValue(sp::move(mats));

	DataValue layouts(DataValue::Type::ARRAY);
	for (auto &l : set->getLayouts()) { layouts.addValue(encodeMaterialLayout(l, reg)); }
	v.addValue(sp::move(layouts));

	DataValue updated(DataValue::Type::ARRAY);
	set->foreachUpdated([&](core::MaterialId id, NotNull<core::Material>) {
		updated.addInteger(int64_t(id));
	}, false);
	v.addValue(sp::move(updated));

	// The attachment's predefined materials (e.g. SolidImage/EmptyImage) are referenced by id; they
	// also live in `materials[]` above. The mirror needs the predefined LIST (not just the set) so
	// FrameContext::readMaterials can register them for lookup -- otherwise sprites that resolve a
	// predefined texture (SolidImage) find no material and render nothing.
	DataValue predefined(DataValue::Type::ARRAY);
	for (auto &m : att->getPredefinedMaterials()) { predefined.addInteger(int64_t(m->getId())); }
	v.addValue(sp::move(predefined));
	return v;
}

Bytes QueueCodec::encodeQueue(const core::Queue &queue,
		const HashMap<const core::MaterialAttachment *, Rc<core::MaterialSet>> &materials,
		ObjectRegistry &registry) {
	// Everything this encoding shares belongs to the queue being encoded, and is released with it.
	ObjectRegistry::QueueScope scope(registry, registry.get(const_cast<core::Queue *>(&queue)));
	QueueEncoder enc(registry);

	// reach into the queue via the public getters (encode is read-only)
	for (auto a : queue.getAttachments()) { enc.collectAttachment(a); }
	for (auto p : queue.getPasses()) { enc.collectPass(p); }
	for (auto p : queue.getPrograms()) { enc.collectProgram(p); }
	for (auto p : queue.getGraphicPipelines()) { enc.collectGraphicPipeline(p); }
	for (auto p : queue.getComputePipelines()) { enc.collectComputePipeline(p); }
	for (auto t : queue.getTextureSetLayouts()) { enc.collectTextureSetLayout(t); }
	for (auto a : queue.getInputAttachments()) { enc.collectAttachment(a); }
	for (auto a : queue.getOutputAttachments()) { enc.collectAttachment(a); }

	DataValue root(DataValue::Type::DICTIONARY);
	root.setInteger(int64_t(kCodecVersion), "v");
	root.setString(queue.getName(), "name");
	root.setInteger(ei(queue.getDefaultSyncPassState()), "syncState");
	// The graph's own description, so the client's mirror answers getApi()/getTypeTag().
	root.setInteger(ei(queue.getApi()), "api");
	root.setInteger(queue.getTypeTag(), "typeTag");
	root.setInteger(ei(queue.getDamageFlags()), "damage");

	root.setValue(QueueEncoder::emitTable(enc.programs,
						  [&](const ProgramData *p) { return enc.emitProgram(p); }),
			"programs");
	root.setValue(QueueEncoder::emitTable(enc.graphicPipelines,
						  [&](const GraphicPipelineData *p) { return enc.emitGraphicPipeline(p); }),
			"graphicPipelines");
	root.setValue(QueueEncoder::emitTable(enc.computePipelines,
						  [&](const ComputePipelineData *p) { return enc.emitComputePipeline(p); }),
			"computePipelines");
	root.setValue(QueueEncoder::emitTable(enc.pipelineFamilies,
						  [&](const PipelineFamilyData *f) { return enc.emitPipelineFamily(f); }),
			"pipelineFamilies");
	root.setValue(
			QueueEncoder::emitTable(enc.textureSets,
					[&](const TextureSetLayoutData *t) { return enc.emitTextureSetLayout(t); }),
			"textureSets");
	root.setValue(QueueEncoder::emitTable(enc.attachments,
						  [&](const AttachmentData *a) { return enc.emitAttachment(a); }),
			"attachments");
	root.setValue(QueueEncoder::emitTable(enc.attachmentPasses,
						  [&](const AttachmentPassData *a) { return enc.emitAttachmentPass(a); }),
			"attachmentPasses");
	root.setValue(
			QueueEncoder::emitTable(enc.attachmentSubpasses,
					[&](const AttachmentSubpassData *a) { return enc.emitAttachmentSubpass(a); }),
			"attachmentSubpasses");
	root.setValue(QueueEncoder::emitTable(enc.subpasses,
						  [&](const SubpassData *s) { return enc.emitSubpass(s); }),
			"subpasses");
	root.setValue(QueueEncoder::emitTable(enc.pipelineLayouts,
						  [&](const PipelineLayoutData *l) { return enc.emitPipelineLayout(l); }),
			"pipelineLayouts");
	root.setValue(QueueEncoder::emitTable(enc.descriptorSets,
						  [&](const DescriptorSetData *s) { return enc.emitDescriptorSet(s); }),
			"descriptorSets");
	root.setValue(QueueEncoder::emitTable(enc.descriptors,
						  [&](const PipelineDescriptor *d) { return enc.emitDescriptor(d); }),
			"descriptors");
	root.setValue(QueueEncoder::emitTable(enc.passes,
						  [&](const QueuePassData *p) { return enc.emitPass(p); }),
			"passes");

	DataValue input(DataValue::Type::ARRAY);
	for (auto a : queue.getInputAttachments()) { input.addInteger(enc.attachments.ref(a)); }
	root.setValue(sp::move(input), "input");

	DataValue output(DataValue::Type::ARRAY);
	for (auto a : queue.getOutputAttachments()) { output.addInteger(enc.attachments.ref(a)); }
	root.setValue(sp::move(output), "output");

	// resources
	if (auto res = queue.getInternalResource()) {
		root.setValue(encodeResourceValue(*res, registry), "internalResource");
	}
	DataValue linked(DataValue::Type::ARRAY);
	for (auto &it : queue.getLinkedResources()) {
		linked.addValue(encodeResourceValue(*it, registry));
	}
	root.setValue(sp::move(linked), "linkedResources");

	// QueueData also caches pointers to a few built-in resource entries by name
	if (auto res = queue.getInternalResource()) {
		// names are looked back up after the internal resource is rebuilt on decode
		for (auto img : res->getImages()) {
			if (img == res->getImage(core::EmptyTextureName)) {
				root.setString(img->key, "emptyImage");
			}
			if (img == res->getImage(core::SolidTextureName)) {
				root.setString(img->key, "solidImage");
			}
		}
		for (auto buf : res->getBuffers()) {
			if (buf == res->getBuffer(core::EmptyBufferName)) {
				root.setString(buf->key, "emptyBuffer");
			}
		}
	}

	// materials (from the argument only; one entry per shared MaterialSet)
	DataValue materialsArr(DataValue::Type::ARRAY);
	for (auto &it : materials) {
		if (it.second) {
			materialsArr.addValue(encodeMaterialSet(it.first, it.second.get(), enc, registry));
		}
	}
	root.setValue(sp::move(materialsArr), "materials");

	return data::write(root, data::EncodeFormat::Cbor);
}

// --- Queue decode ----------------------------------------------------------

namespace {

using namespace core;

// deref a ref-index into a freshly-allocated node table
template <typename T>
static T *deref(const Vector<T *> &tbl, int64_t idx) {
	return (idx >= 0 && size_t(idx) < tbl.size()) ? tbl[idx] : nullptr;
}

template <typename T, typename Out, typename Fn>
static void derefArray(const DataValue &node, size_t idx, const Vector<T *> &tbl, Out &out,
		Fn &&push) {
	for (auto &e : node.getValue(idx).getArray()) {
		if (auto p = deref(tbl, e.getInteger())) {
			push(out, p);
		}
	}
}

// --- shared material rebuild (gAPI objects resolve by id; all fields below are public) ---

static MaterialImage decodeMaterialImage(const DataValue &in, ObjectFactory &factory) {
	// [imageId, viewId, sampler, set, descriptor, info]; the view is a thin id-handle. The owning
	// ImageData is resolved from the resource decode (registered by gAPI object id) so material info
	// (`it.image->image->getIndex()`) works for predefined materials -- it stays null only if the
	// referenced image is not part of any decoded resource.
	auto imageId = uint64_t(at(in, 0).getInteger());
	MaterialImage mi;
	mi.dynamic = factory.resolveDynamicImage(imageId);
	mi.image = mi.dynamic ? &mi.dynamic->data : factory.resolveImageData(imageId);
	mi.sampler = uint16_t(at(in, 2).getInteger());
	mi.set = uint32_t(at(in, 3).getInteger());
	mi.descriptor = uint32_t(at(in, 4).getInteger());
	mi.info = valueToImageViewInfo(at(in, 5));
	auto imgObj = static_cast<ImageObject *>(factory.resolveObject(imageId));
	mi.view = factory.makeImageView(uint64_t(at(in, 1).getInteger()), Rc<ImageObject>(imgObj),
			mi.info);
	return mi;
}

static MaterialLayout decodeMaterialLayout(const DataValue &ln, ObjectFactory &factory) {
	// [usedImageSlots, slots[]]; slot = [viewId, refCount]; slot views resolve from the factory
	// cache populated while decoding this set's material images. The gAPI TextureSet stays null.
	MaterialLayout lay;
	lay.usedImageSlots = uint32_t(at(ln, 0).getInteger());
	for (auto &sn : at(ln, 1).getArray()) {
		MaterialImageSlot slot;
		slot.image = Rc<ImageView>(
				static_cast<ImageView *>(factory.resolveObject(uint64_t(at(sn, 0).getInteger()))));
		slot.refCount = uint32_t(at(sn, 1).getInteger());
		lay.imageSlots.emplace_back(sp::move(slot));
	}
	return lay;
}

} // namespace

bool QueueCodec::decodeQueue(core::Queue &queue, BytesView bytes, ObjectFactory &factory) {
	auto root = data::read<mem_std::Interface>(bytes);
	if (!root.isDictionary() || root.getInteger("v") != int64_t(kCodecVersion)) {
		return false;
	}

	auto data = queue._data;
	auto pool = data->pool;

	// Hoisted out of the perform block so the material pass (after resources) can resolve owner
	// attachments and target texture-set layouts by node-table index (material pipelines resolve by
	// key against the queue itself).
	Vector<TextureSetLayoutData *> textureSets;
	Vector<AttachmentData *> attachments;

	memory::perform([&] {
		data->key = StringView(root.getString("name")).pdup(pool);
		data->compiled = true;
		data->defaultSyncPassState = core::FrameRenderPassState(root.getInteger("syncState"));
		data->api = core::InstanceApi(root.getInteger("api"));
		data->typeTag = uint32_t(root.getInteger("typeTag"));
		data->damage = core::QueueDamageFlags(root.getInteger("damage"));

		// 1) allocate every node empty; build index -> ptr tables
		auto alloc = [&](const char *key, auto &tbl, auto makeNode) {
			auto &arr = root.getValue(key).getArray();
			tbl.reserve(arr.size());
			for (size_t i = 0; i < arr.size(); ++i) { tbl.emplace_back(makeNode()); }
		};

		Vector<ProgramData *> programs;
		Vector<GraphicPipelineData *> graphicPipelines;
		Vector<ComputePipelineData *> computePipelines;
		Vector<PipelineFamilyData *> pipelineFamilies;
		Vector<AttachmentPassData *> attachmentPasses;
		Vector<AttachmentSubpassData *> attachmentSubpasses;
		Vector<SubpassData *> subpasses;
		Vector<PipelineLayoutData *> pipelineLayouts;
		Vector<DescriptorSetData *> descriptorSets;
		Vector<PipelineDescriptor *> descriptors;
		Vector<QueuePassData *> passes;

		alloc("programs", programs, [&] { return new (pool) ProgramData(); });
		alloc("graphicPipelines", graphicPipelines,
				[&] { return new (pool) GraphicPipelineData(); });
		alloc("computePipelines", computePipelines,
				[&] { return new (pool) ComputePipelineData(); });
		alloc("pipelineFamilies", pipelineFamilies,
				[&] { return new (pool) PipelineFamilyData(); });
		alloc("textureSets", textureSets, [&] { return new (pool) TextureSetLayoutData(); });
		alloc("attachments", attachments, [&] { return new (pool) AttachmentData(); });
		alloc("attachmentPasses", attachmentPasses,
				[&] { return new (pool) AttachmentPassData(); });
		alloc("attachmentSubpasses", attachmentSubpasses,
				[&] { return new (pool) AttachmentSubpassData(); });
		alloc("subpasses", subpasses, [&] { return new (pool) SubpassData(); });
		alloc("pipelineLayouts", pipelineLayouts, [&] { return new (pool) PipelineLayoutData(); });
		alloc("descriptorSets", descriptorSets, [&] { return new (pool) DescriptorSetData(); });
		alloc("descriptors", descriptors, [&] { return new (pool) PipelineDescriptor(); });
		alloc("passes", passes, [&] { return new (pool) QueuePassData(); });

		auto keyOf = [&](const DataValue &n) {
			return StringView(at(n, 0).getString()).pdup(pool);
		};

		// 2) fill nodes (field order documented at the matching emitters in QueueEncoder)
		auto &progArr = root.getValue("programs").getArray();
		for (size_t i = 0; i < programs.size(); ++i) {
			auto &n = progArr[i];
			auto p = programs[i];
			p->key = keyOf(n);
			p->stage = core::ProgramStage(at(n, 1).getInteger());
			auto spv = bytesAt(n, 2).pdup(pool);
			p->data = SpanView<uint32_t>(reinterpret_cast<const uint32_t *>(spv.data()),
					spv.size() / sizeof(uint32_t));
			p->program = factory.makeShader(uint64_t(at(n, 3).getInteger()), p->stage);
		}

		auto &tslArr = root.getValue("textureSets").getArray();
		for (size_t i = 0; i < textureSets.size(); ++i) {
			auto &n = tslArr[i];
			auto t = textureSets[i];
			t->key = keyOf(n);
			t->queue = data;
			t->imageCount = uint32_t(at(n, 1).getInteger());
			t->imageCountIndexed = uint32_t(at(n, 2).getInteger());
			t->bufferCount = uint32_t(at(n, 3).getInteger());
			t->bufferCountIndexed = uint32_t(at(n, 4).getInteger());
			for (auto &sv : at(n, 5).getArray()) { t->samplers.emplace_back(valueToSampler(sv)); }
			t->layout = factory.makeTextureSetLayout(uint64_t(at(n, 6).getInteger()), t->imageCount,
					uint32_t(t->samplers.size()));
			derefArray(n, 7, pipelineLayouts, t->bindingLayouts,
					[](auto &out, auto p) { out.emplace_back(p); });
		}

		auto &gpArr = root.getValue("graphicPipelines").getArray();
		for (size_t i = 0; i < graphicPipelines.size(); ++i) {
			auto &n = gpArr[i];
			auto p = graphicPipelines[i];
			p->key = keyOf(n);
			p->dynamicState = core::DynamicState(at(n, 1).getInteger());
			auto mat = bytesAt(n, 2);
			if (mat.size() >= sizeof(PipelineMaterialInfo)) {
				PipelineMaterialInfo mi;
				memcpy(&mi, mat.data(), sizeof(PipelineMaterialInfo));
				p->material = mi;
			}
			p->subpass = deref(subpasses, refAt(n, 3));
			p->layout = deref(pipelineLayouts, refAt(n, 4));
			for (auto &sv : at(n, 5).getArray()) {
				if (auto prog = deref(programs, sv.getInteger())) {
					p->shaders.emplace_back(SpecializationInfo(prog));
				}
			}
			p->pipeline = factory.makeGraphicPipeline(uint64_t(at(n, 6).getInteger()));
			p->family = deref(pipelineFamilies, refAt(n, 7));
		}

		auto &cpArr = root.getValue("computePipelines").getArray();
		for (size_t i = 0; i < computePipelines.size(); ++i) {
			auto &n = cpArr[i];
			auto p = computePipelines[i];
			p->key = keyOf(n);
			p->subpass = deref(subpasses, refAt(n, 1));
			p->layout = deref(pipelineLayouts, refAt(n, 2));
			if (auto prog = deref(programs, refAt(n, 3))) {
				p->shader = SpecializationInfo(prog);
			}
			p->pipeline = factory.makeComputePipeline(uint64_t(at(n, 4).getInteger()),
					uint32_t(at(n, 5).getInteger()), uint32_t(at(n, 6).getInteger()),
					uint32_t(at(n, 7).getInteger()));
			p->family = deref(pipelineFamilies, refAt(n, 8));
		}

		auto &apArr = root.getValue("attachmentPasses").getArray();
		auto &asArr = root.getValue("attachmentSubpasses").getArray();
		auto &spArr = root.getValue("subpasses").getArray();
		auto &plArr = root.getValue("pipelineLayouts").getArray();
		auto &dsArr = root.getValue("descriptorSets").getArray();
		auto &dArr = root.getValue("descriptors").getArray();
		auto &atArr = root.getValue("attachments").getArray();
		auto &passArr = root.getValue("passes").getArray();

		// attachments
		for (size_t i = 0; i < attachments.size(); ++i) {
			auto &n = atArr[i];
			auto a = attachments[i];
			a->key = keyOf(n);
			a->queue = data;
			a->id = uint64_t(at(n, 1).getInteger());
			a->ops = core::AttachmentOps(at(n, 2).getInteger());
			a->type = core::AttachmentType(at(n, 3).getInteger());
			a->usage = core::AttachmentUsage(at(n, 4).getInteger());
			a->outputState = core::FrameRenderPassState(at(n, 5).getInteger());
			a->transient = at(n, 6).getBool();
			derefArray(n, 7, attachmentPasses, a->passes,
					[](auto &out, auto p) { out.emplace_back(p); });
		}

		// attachment passes
		for (size_t i = 0; i < attachmentPasses.size(); ++i) {
			auto &n = apArr[i];
			auto a = attachmentPasses[i];
			a->key = keyOf(n);
			a->attachment = deref(attachments, refAt(n, 1));
			a->pass = deref(passes, refAt(n, 2));
			a->index = uint32_t(at(n, 3).getInteger());
			a->ops = core::AttachmentOps(at(n, 4).getInteger());
			a->initialLayout = core::AttachmentLayout(at(n, 5).getInteger());
			a->finalLayout = core::AttachmentLayout(at(n, 6).getInteger());
			a->loadOp = core::AttachmentLoadOp(at(n, 7).getInteger());
			a->storeOp = core::AttachmentStoreOp(at(n, 8).getInteger());
			a->stencilLoadOp = core::AttachmentLoadOp(at(n, 9).getInteger());
			a->stencilStoreOp = core::AttachmentStoreOp(at(n, 10).getInteger());
			uint32_t cm = uint32_t(at(n, 11).getInteger());
			a->colorMode = reinterpret_cast<core::ColorMode &>(cm);
			a->dependency = valueToDep(at(n, 12));
			derefArray(n, 13, descriptors, a->descriptors,
					[](auto &out, auto p) { out.emplace_back(p); });
			derefArray(n, 14, attachmentSubpasses, a->subpasses,
					[](auto &out, auto p) { out.emplace_back(p); });
		}

		// attachment subpasses
		for (size_t i = 0; i < attachmentSubpasses.size(); ++i) {
			auto &n = asArr[i];
			auto a = attachmentSubpasses[i];
			a->key = keyOf(n);
			a->pass = deref(attachmentPasses, refAt(n, 1));
			a->subpass = deref(subpasses, refAt(n, 2));
			a->layout = core::AttachmentLayout(at(n, 3).getInteger());
			a->usage = core::AttachmentUsage(at(n, 4).getInteger());
			a->ops = core::AttachmentOps(at(n, 5).getInteger());
			a->dependency = valueToDep(at(n, 6));
			uint32_t bl = uint32_t(at(n, 7).getInteger());
			a->blendInfo = reinterpret_cast<core::BlendInfo &>(bl);
		}

		// subpasses
		for (size_t i = 0; i < subpasses.size(); ++i) {
			auto &n = spArr[i];
			auto s = subpasses[i];
			s->key = keyOf(n);
			s->pass = deref(passes, refAt(n, 1));
			s->index = uint32_t(at(n, 2).getInteger());
			for (auto &e : at(n, 3).getArray()) {
				if (auto p = deref(graphicPipelines, e.getInteger())) {
					s->graphicPipelines.emplace(p);
				}
			}
			for (auto &e : at(n, 4).getArray()) {
				if (auto p = deref(computePipelines, e.getInteger())) {
					s->computePipelines.emplace(p);
				}
			}
			derefArray(n, 5, attachmentSubpasses, s->inputImages,
					[](auto &out, auto p) { out.emplace_back(p); });
			derefArray(n, 6, attachmentSubpasses, s->outputImages,
					[](auto &out, auto p) { out.emplace_back(p); });
			derefArray(n, 7, attachmentSubpasses, s->resolveImages,
					[](auto &out, auto p) { out.emplace_back(p); });
			s->depthStencil = deref(attachmentSubpasses, refAt(n, 8));
			for (auto &e : at(n, 9).getArray()) {
				s->preserve.emplace_back(uint32_t(e.getInteger()));
			}
		}

		// pipeline layouts
		for (size_t i = 0; i < pipelineLayouts.size(); ++i) {
			auto &n = plArr[i];
			auto l = pipelineLayouts[i];
			l->key = keyOf(n);
			l->pass = deref(passes, refAt(n, 1));
			l->index = uint32_t(at(n, 2).getInteger());
			l->textureSetLayout = deref(textureSets, refAt(n, 3));
			derefArray(n, 4, descriptorSets, l->sets,
					[](auto &out, auto p) { out.emplace_back(p); });
			derefArray(n, 5, graphicPipelines, l->graphicPipelines,
					[](auto &out, auto p) { out.emplace_back(p); });
			derefArray(n, 6, computePipelines, l->computePipelines,
					[](auto &out, auto p) { out.emplace_back(p); });
			l->defaultFamily = deref(pipelineFamilies, refAt(n, 7));
			derefArray(n, 8, pipelineFamilies, l->families,
					[](auto &out, auto p) { out.emplace_back(p); });
		}

		// pipeline families (graphicPipelines/computePipelines/layout are all references into the
		// tables allocated above; readMaterials walks layout->families->graphicPipelines)
		auto &pfArr = root.getValue("pipelineFamilies").getArray();
		for (size_t i = 0; i < pipelineFamilies.size(); ++i) {
			auto &n = pfArr[i];
			auto f = pipelineFamilies[i];
			f->key = keyOf(n);
			f->layout = deref(pipelineLayouts, refAt(n, 1));
			derefArray(n, 2, graphicPipelines, f->graphicPipelines,
					[](auto &out, auto p) { out.emplace_back(p); });
			derefArray(n, 3, computePipelines, f->computePipelines,
					[](auto &out, auto p) { out.emplace_back(p); });
		}

		// descriptor sets
		for (size_t i = 0; i < descriptorSets.size(); ++i) {
			auto &n = dsArr[i];
			auto s = descriptorSets[i];
			s->key = keyOf(n);
			s->layout = deref(pipelineLayouts, refAt(n, 1));
			s->index = uint32_t(at(n, 2).getInteger());
			derefArray(n, 3, descriptors, s->descriptors,
					[](auto &out, auto p) { out.emplace_back(p); });
		}

		// descriptors
		for (size_t i = 0; i < descriptors.size(); ++i) {
			auto &n = dArr[i];
			auto d = descriptors[i];
			d->key = keyOf(n);
			d->set = deref(descriptorSets, refAt(n, 1));
			d->attachment = deref(attachmentPasses, refAt(n, 2));
			d->type = core::DescriptorType(at(n, 3).getInteger());
			d->stages = core::ProgramStage(at(n, 4).getInteger());
			d->layout = core::AttachmentLayout(at(n, 5).getInteger());
			d->count = uint32_t(at(n, 6).getInteger());
			d->index = uint32_t(at(n, 7).getInteger());
			d->requestFlags = core::DescriptorFlags(at(n, 8).getInteger());
			d->deviceFlags = core::DescriptorFlags(at(n, 9).getInteger());
		}

		// passes
		for (size_t i = 0; i < passes.size(); ++i) {
			auto &n = passArr[i];
			auto p = passes[i];
			p->key = keyOf(n);
			p->queue = data;
			p->type = core::PassType(at(n, 1).getInteger());
			p->ordering = core::RenderOrdering(uint32_t(at(n, 2).getInteger()));
			p->hasUpdateAfterBind = at(n, 3).getBool();
			p->acquireTimestamps = uint32_t(at(n, 4).getInteger());
			derefArray(n, 5, attachmentPasses, p->attachments,
					[](auto &out, auto x) { out.emplace_back(x); });
			derefArray(n, 6, subpasses, p->subpasses,
					[](auto &out, auto x) { out.emplace_back(x); });
			derefArray(n, 7, pipelineLayouts, p->pipelineLayouts,
					[](auto &out, auto x) { out.emplace_back(x); });
			for (auto &dv : at(n, 8).getArray()) {
				core::SubpassDependency dep;
				dep.srcSubpass = uint32_t(at(dv, 0).getInteger());
				dep.srcStage = core::PipelineStage(at(dv, 1).getInteger());
				dep.srcAccess = core::AccessType(at(dv, 2).getInteger());
				dep.dstSubpass = uint32_t(at(dv, 3).getInteger());
				dep.dstStage = core::PipelineStage(at(dv, 4).getInteger());
				dep.dstAccess = core::AccessType(at(dv, 5).getInteger());
				dep.byRegion = at(dv, 6).getBool();
				p->dependencies.emplace_back(dep);
			}
			p->impl = factory.makeRenderPass(uint64_t(at(n, 9).getInteger()), p->type,
					uint64_t(at(n, 10).getInteger()));
			// stub QueuePass so QueueData::clear() can invalidate it safely on teardown
			p->pass = Rc<core::QueuePass>::alloc();
		}

		// 3) top-level tables and lists
		for (auto p : programs) { data->programs.emplace(p); }
		for (auto p : graphicPipelines) { data->graphicPipelines.emplace(p); }
		for (auto p : computePipelines) { data->computePipelines.emplace(p); }
		for (auto t : textureSets) { data->textureSets.emplace(t); }
		for (auto a : attachments) { data->attachments.emplace(a); }
		for (auto p : passes) { data->passes.emplace(p); }

		for (auto &e : root.getValue("input").getArray()) {
			if (auto a = deref(attachments, e.getInteger())) {
				data->input.emplace_back(a);
			}
		}
		for (auto &e : root.getValue("output").getArray()) {
			if (auto a = deref(attachments, e.getInteger())) {
				data->output.emplace_back(a);
			}
		}
	}, queue._data->pool);

	// 4) resources (rebuilt as standalone core::Resource objects, then linked)
	if (root.getValue("internalResource").isArray()) {
		data->resource = decodeResourceValue(root.getValue("internalResource"), factory);
	}
	for (auto &lr : root.getValue("linkedResources").getArray()) {
		if (auto r = decodeResourceValue(lr, factory)) {
			memory::perform([&] { data->linked.emplace(sp::move(r)); }, pool);
		}
	}
	if (data->resource) {
		if (root.hasValue("emptyImage")) {
			data->emptyImage = data->resource->getImage(root.getString("emptyImage"));
		}
		if (root.hasValue("solidImage")) {
			data->solidImage = data->resource->getImage(root.getString("solidImage"));
		}
		if (root.hasValue("emptyBuffer")) {
			data->emptyBuffer = data->resource->getBuffer(root.getString("emptyBuffer"));
		}
	}

	// 5) materials (rebuilt after resources so the factory's image/view cache is populated; each
	// shared MaterialSet is installed onto a mirror MaterialAttachment placed in its owner
	// AttachmentData::attachment, mirroring the server-side getAttachments()->getMaterials() path and
	// released by QueueData::clear() on teardown). gAPI objects resolve back through the factory by
	// id; the per-image ImageData, dynamic instances, atlas, owned data and gAPI TextureSets stay
	// null on the mirror (see the encode comment).
	for (auto &m : root.getValue("materials").getArray()) {
		auto attData = deref(attachments, refAt(m, 0));
		if (!attData) {
			continue;
		}
		auto layout = deref(textureSets, refAt(m, 1));

		auto att = Rc<core::MaterialAttachment>::alloc();
		att->_data = attData;
		att->_targetLayout = layout;

		auto set = Rc<core::MaterialSet>::create(uint32_t(at(m, 2).getInteger()), att.get());
		set->_generation = uint64_t(at(m, 3).getInteger());

		// highest server-assigned id in this set; the client owns the queue and allocates new
		// material ids itself, so the mirror's counter must resume just past the shared range
		core::MaterialId maxId = 0;

		// materials first: makeImageView caches id -> view so the layout slots below resolve them
		for (auto &mn : at(m, 4).getArray()) {
			auto id = core::MaterialId(at(mn, 0).getInteger());
			if (id != core::Material::MaterialIdInitial && id > maxId) {
				maxId = id;
			}
			auto layoutIndex = uint32_t(at(mn, 1).getInteger());
			auto pipeline = queue.getGraphicPipeline(at(mn, 2).getString());
			auto bufferId = uint64_t(at(mn, 3).getInteger());

			Vector<core::MaterialImage> images;
			for (auto &in : at(mn, 4).getArray()) {
				images.emplace_back(decodeMaterialImage(in, factory));
			}

			auto mat = Rc<core::Material>::create(id, pipeline, sp::move(images), Rc<Ref>());
			mat->_layoutIndex = layoutIndex;
			if (auto buf = factory.resolveObject(bufferId)) {
				mat->_buffer = Rc<core::BufferObject>(static_cast<core::BufferObject *>(buf));
			}
			set->_materials.emplace(mat->getId(), sp::move(mat));
		}

		for (auto &ln : at(m, 5).getArray()) {
			set->getLayouts().emplace_back(decodeMaterialLayout(ln, factory));
		}

		for (auto &un : at(m, 6).getArray()) {
			set->_updatedMaterials.emplace_back(core::MaterialId(un.getInteger()));
		}

		// resume allocation a number next after the max shared MaterialId
		att->_attachmentMaterialId = maxId + 1;

		att->setMaterials(set);

		// Re-bind the predefined materials by id to the SAME Material objects now in the set (do not
		// call addPredefinedMaterials -- it would re-allocate their ids). FrameContext::readMaterials
		// registers exactly this list for material lookup, so a missing list means predefined textures
		// like SolidImage resolve to no material.
		for (auto &pid : at(m, 7).getArray()) {
			auto mIt = set->getMaterials().find(core::MaterialId(pid.getInteger()));
			if (mIt != set->getMaterials().end()) {
				att->_predefinedMaterials.emplace_back(mIt->second);
			}
		}

		attData->attachment = att;
	}

	// 6) wrap in a Queue (friend access to adopt the prebuilt data; bypasses Queue::init)
	if (data->resource) {
		data->resource->setOwner(&queue);
	}

	return true;
}

// --- Material update codec (server -> client push for an already-shared queue) ---------------

Bytes QueueCodec::encodeMaterials(uint64_t queueId, core::MaterialSet &set,
		ObjectRegistry &registry) {
	ObjectRegistry::QueueScope scope(registry, queueId);
	auto owner = set.getOwner();
	if (!owner || !owner->getData()) {
		return Bytes();
	}

	DataValue root(DataValue::Type::DICTIONARY);
	root.setInteger(int64_t(kCodecVersion), "v");
	root.setInteger(int64_t(queueId), "queue");
	root.setString(owner->getData()->key, "owner");
	root.setInteger(int64_t(set.getImagesInSet()), "imagesInSet");
	root.setInteger(int64_t(set.getGeneration()), "generation");

	DataValue mats(DataValue::Type::ARRAY);
	for (auto &it : set.getMaterials()) {
		mats.addValue(encodeMaterial(it.second.get(), registry));
	}
	root.setValue(sp::move(mats), "materials");

	DataValue layouts(DataValue::Type::ARRAY);
	for (auto &l : set.getLayouts()) { layouts.addValue(encodeMaterialLayout(l, registry)); }
	root.setValue(sp::move(layouts), "layouts");

	DataValue updated(DataValue::Type::ARRAY);
	set.foreachUpdated([&](core::MaterialId id, NotNull<core::Material>) {
		updated.addInteger(int64_t(id));
	}, false);
	root.setValue(sp::move(updated), "updated");

	return data::write(root, data::EncodeFormat::Cbor);
}

bool QueueCodec::decodeMaterials(BytesView bytes, ObjectFactory &factory) {
	auto root = data::read<mem_std::Interface>(bytes);
	if (!root.isDictionary() || root.getInteger("v") != int64_t(kCodecVersion)) {
		return false;
	}

	auto queue = factory.resolveQueue(uint64_t(root.getInteger("queue")));
	if (!queue) {
		return false;
	}

	// resolve the existing mirror MaterialAttachment by key and replace its MaterialSet in place
	auto attData = queue->getAttachment(root.getString("owner"));
	if (!attData || attData->type != core::AttachmentType::Material || !attData->attachment) {
		return false;
	}
	auto att = static_cast<core::MaterialAttachment *>(attData->attachment.get());

	auto set = Rc<core::MaterialSet>::create(uint32_t(root.getInteger("imagesInSet")), att);
	set->_generation = uint64_t(root.getInteger("generation"));

	core::MaterialId maxId = 0;
	// materials first: makeImageView caches id -> view so the layout slots below resolve them
	for (auto &mn : root.getValue("materials").getArray()) {
		auto id = core::MaterialId(at(mn, 0).getInteger());
		if (id != core::Material::MaterialIdInitial && id > maxId) {
			maxId = id;
		}
		auto layoutIndex = uint32_t(at(mn, 1).getInteger());
		auto pipeline = queue->getGraphicPipeline(at(mn, 2).getString());
		auto bufferId = uint64_t(at(mn, 3).getInteger());

		Vector<core::MaterialImage> images;
		for (auto &in : at(mn, 4).getArray()) {
			images.emplace_back(decodeMaterialImage(in, factory));
		}

		auto mat = Rc<core::Material>::create(id, pipeline, sp::move(images), Rc<Ref>());
		mat->_layoutIndex = layoutIndex;
		if (auto buf = factory.resolveObject(bufferId)) {
			mat->_buffer = Rc<core::BufferObject>(static_cast<core::BufferObject *>(buf));
		}
		set->_materials.emplace(mat->getId(), sp::move(mat));
	}

	for (auto &ln : root.getValue("layouts").getArray()) {
		set->getLayouts().emplace_back(decodeMaterialLayout(ln, factory));
	}

	for (auto &un : root.getValue("updated").getArray()) {
		set->_updatedMaterials.emplace_back(core::MaterialId(un.getInteger()));
	}

	// resume allocation a number next after the max shared MaterialId
	att->_attachmentMaterialId = maxId + 1;

	att->setMaterials(set);
	return true;
}

// --- the typed wire format for input and layers ----------------------------
//
// See XLRemoteSerialize.h for the envelope and record layouts.

namespace {

// Batch header: [u64 windowId][u16 recordSize][u16 reserved][u32 count]
constexpr size_t kBatchHeaderSize = sizeof(uint64_t) + sizeof(uint16_t) * 2 + sizeof(uint32_t);

// Which 16-byte variant the trailing part of an InputEventData record carries, taken from the
// event through InputEventInfo. The range is checked before indexing, as InputEventData::hasInput()
// does: `event` may come off the wire.
static sprt::window::InputEventDataType variantOf(sprt::window::InputEventName event) {
	auto idx = toInt(event);
	if (idx >= toInt(sprt::window::InputEventName::Max)) {
		return sprt::window::InputEventDataType::None;
	}
	return sprt::window::InputEventInfo[idx].dataType;
}

static void writeBatchHeader(WireWriter &w, uint64_t windowId, uint16_t recordSize,
		uint32_t count) {
	w.writeU64(windowId);
	w.writeU16(recordSize);
	w.writeU16(0); // reserved: keeps the count 4-byte aligned and leaves room for a flag
	w.writeU32(count);
}

/* Parse the envelope and leave the reader positioned at the first record. Returns false for a
 * malformed batch; the record count (possibly zero) goes to `outCount`. */
static bool readBatchHeader(BytesViewNetwork &in, uint64_t &outWindowId, uint16_t &outRecordSize,
		uint32_t &outCount, uint16_t minimumRecordSize) {
	outCount = 0;
	if (in.size() < kBatchHeaderSize) {
		return false;
	}
	outWindowId = in.readUnsigned64();
	outRecordSize = uint16_t(in.readUnsigned16());
	in.readUnsigned16(); // reserved
	auto count = in.readUnsigned32();

	// A record shorter than what this build reads is undecodable; a longer one is a newer peer.
	if (outRecordSize < minimumRecordSize) {
		return false;
	}
	if (count && in.size() / outRecordSize < count) {
		return false; // truncated: fewer whole records than the header claims
	}
	outCount = count;
	return true;
}

} // namespace

Value serializeInputTrace(const core::InputTraceBatch &trace) {
	Value result;
	result.addInteger(1);
	result.addInteger(trace.overflow);
	result.addInteger(int64_t(trace.sent));
	auto &samples = result.addValue(Value(Value::Type::ARRAY));
	for (auto &sample : trace.samples) {
		auto &row = samples.emplace();
		for (auto value : {sample.source.origin, sample.source.native, sample.source.host,
				 sample.source.routed, sample.source.forwarded, uint64_t(sample.id),
				 uint64_t(sample.event), sample.dispatched, sample.handled, sample.acquired,
				 sample.visitBegin, sample.commandsReady, sample.source.until}) {
			row.addInteger(int64_t(value));
		}
	}
	if (const auto &image = trace.image; image.serial) {
		auto &timing = result.addValue(Value(Value::Type::ARRAY));
		for (auto stamp : {image.serial, image.deadline, image.wake, image.run, image.convert,
				 image.converted, image.runDone, image.mailbox, image.consumed}) {
			timing.addInteger(int64_t(stamp));
		}
	}
	return result;
}

Rc<core::InputTraceBatch> deserializeInputTrace(const Value &value) {
	if (!value.isArray() || (value.size() != 4 && value.size() != 5) || !value.getValue(0).isInteger()
			|| value.getInteger(0) != 1 || !value.getValue(1).isInteger() || value.getInteger(1) < 0
			|| uint64_t(value.getInteger(1)) > maxOf<uint32_t>() || !value.getValue(2).isInteger()
			|| value.getInteger(2) < 0 || !value.getValue(3).isArray()
			|| value.getValue(3).size() > core::InputTraceBatch::MaxSamples) {
		return nullptr;
	}
	auto result = Rc<core::InputTraceBatch>::alloc();
	result->overflow = uint32_t(value.getInteger(1));
	result->sent = uint64_t(value.getInteger(2));
	if (value.size() == 5) {
		const auto &timing = value.getValue(4);
		if (!timing.isArray() || timing.size() != 9 || !timing.getValue(0).getInteger()) {
			return nullptr;
		}
		for (const auto &stamp : timing.asArray()) {
			if (!stamp.isInteger() || stamp.getInteger() < 0) { return nullptr; }
		}
		auto stamp = [&](size_t i) { return uint64_t(timing.getInteger(i)); };
		result->image = {stamp(0), stamp(1), stamp(2), stamp(3), stamp(4), stamp(5),
			stamp(6), stamp(7), stamp(8)};
	}
	for (auto &row : value.getValue(3).asArray()) {
		if (!row.isArray() || (row.size() != 12 && row.size() != 13)) {
			return nullptr;
		}
		for (auto &v : row.asArray()) {
			if (!v.isInteger() || v.getInteger() < 0) {
				return nullptr;
			}
		}
		if (!row.getInteger(0) || uint64_t(row.getInteger(5)) > maxOf<uint32_t>()
				|| uint64_t(row.getInteger(6)) > maxOf<uint32_t>()) {
			return nullptr;
		}
		core::InputTraceSample sample;
		sample.source = {uint64_t(row.getInteger(0)), uint64_t(row.getInteger(1)),
			uint64_t(row.getInteger(2)), uint64_t(row.getInteger(3)), uint64_t(row.getInteger(4))};
		if (row.size() == 13) {
			sample.source.until = uint64_t(row.getInteger(12));
		}
		if (sample.source.until
				&& (sample.source.until < sample.source.native
						|| sample.source.until - sample.source.native > 120'000'000'000)) {
			return nullptr;
		}
		sample.id = uint32_t(row.getInteger(5));
		sample.event = uint32_t(row.getInteger(6));
		sample.dispatched = uint64_t(row.getInteger(7));
		sample.handled = uint64_t(row.getInteger(8));
		sample.acquired = uint64_t(row.getInteger(9));
		sample.visitBegin = uint64_t(row.getInteger(10));
		sample.commandsReady = uint64_t(row.getInteger(11));
		result->samples.emplace_back(sample);
	}
	return result;
}

void serializeInputEvents(Bytes &out, uint64_t windowId, SpanView<core::InputEventData> events) {
	const bool traced = sprt::any_of(events.begin(), events.end(),
			[](const auto &e) { return e.trace.origin != 0; });
	const auto recordSize = kInputEventRecordSize + (traced ? 48 : 0);
	out.clear();
	out.reserve(kBatchHeaderSize + events.size() * recordSize);

	WireWriter w(out);
	writeBatchHeader(w, windowId, uint16_t(recordSize), uint32_t(events.size()));

	for (auto &e : events) {
		w.writeU32(e.id);
		w.writeU32(toInt(e.event));

		// union #1 is always the `input` variant: InputEventType::Custom is not in InputEventInfo,
		// and `custom` has the same shape (u32, u32, f32, f32) anyway.
		w.writeU32(toInt(e.input.button));
		w.writeU32(uint32_t(toInt(e.input.modifiers)));
		w.writeFloatBits(e.input.x);
		w.writeFloatBits(e.input.y);

		switch (variantOf(e.event)) {
		case sprt::window::InputEventDataType::Point:
			w.writeFloatBits(e.point.valueX);
			w.writeFloatBits(e.point.valueY);
			w.writeFloatBits(e.point.density);
			w.writeZero(4);
			break;
		case sprt::window::InputEventDataType::Key:
			w.writeU16(uint16_t(toInt(e.key.keycode)));
			w.writeU16(uint16_t(toInt(e.key.compose)));
			w.writeU32(e.key.keysym);
			w.writeU32(uint32_t(e.key.keychar));
			w.writeZero(4);
			break;
		case sprt::window::InputEventDataType::Window:
			w.writeU64(uint64_t(toInt(e.window.state)));
			w.writeU64(uint64_t(toInt(e.window.changes)));
			break;
		case sprt::window::InputEventDataType::None: w.writeZero(16); break;
		}
		if (traced) {
			for (auto value : {e.trace.origin, e.trace.native, e.trace.host, e.trace.routed,
					 e.trace.forwarded, e.trace.until}) {
				w.writeU64(value);
			}
		}
	}
}

bool deserializeInputEvents(BytesView payload, uint64_t &outWindowId,
		Vector<core::InputEventData> &out) {
	BytesViewNetwork in(payload.data(), payload.size());
	uint16_t recordSize = 0;
	uint32_t count = 0;
	if (!readBatchHeader(in, outWindowId, recordSize, count, kInputEventRecordSize)) {
		return false;
	}

	out.reserve(count);
	for (uint32_t i = 0; i < count; ++i) {
		auto record = in.readBytes<sprt::endian::network>(recordSize);
		BytesViewNetwork r(record.data(), record.size());

		core::InputEventData e;
		e.id = r.readUnsigned32();
		e.event = core::InputEventName(r.readUnsigned32());
		e.input.button = core::InputMouseButton(r.readUnsigned32());
		e.input.modifiers = core::InputModifier(r.readUnsigned32());
		e.input.x = readFloatBits(r);
		e.input.y = readFloatBits(r);

		// The variant is chosen from the event just read, not from a separate sender claim.
		switch (variantOf(e.event)) {
		case sprt::window::InputEventDataType::Point:
			e.point.valueX = readFloatBits(r);
			e.point.valueY = readFloatBits(r);
			e.point.density = readFloatBits(r);
			break;
		case sprt::window::InputEventDataType::Key:
			e.key.keycode = core::InputKeyCode(r.readUnsigned16());
			e.key.compose = core::InputKeyComposeState(r.readUnsigned16());
			e.key.keysym = r.readUnsigned32();
			e.key.keychar = char32_t(r.readUnsigned32());
			break;
		case sprt::window::InputEventDataType::Window:
			e.window.state = sprt::window::WindowState(r.readUnsigned64());
			e.window.changes = sprt::window::WindowState(r.readUnsigned64());
			break;
		case sprt::window::InputEventDataType::None:
			// An unknown event is kept: the dispatcher ignores an out-of-range name.
			break;
		}
		if (recordSize >= kInputEventRecordSize + 40) {
			r = BytesViewNetwork(record.data() + kInputEventRecordSize,
					recordSize - kInputEventRecordSize);
			e.trace.origin = r.readUnsigned64();
			e.trace.native = r.readUnsigned64();
			e.trace.host = r.readUnsigned64();
			e.trace.routed = r.readUnsigned64();
			e.trace.forwarded = r.readUnsigned64();
			if (recordSize >= kInputEventRecordSize + 48) {
				e.trace.until = r.readUnsigned64();
			}
		}
		out.emplace_back(e);
	}
	return true;
}

void serializeWindowLayers(Bytes &out, uint64_t windowId,
		SpanView<sprt::window::WindowLayer> layers) {
	out.clear();
	out.reserve(kBatchHeaderSize + layers.size() * kWindowLayerRecordSize);

	WireWriter w(out);
	writeBatchHeader(w, windowId, kWindowLayerRecordSize, uint32_t(layers.size()));

	for (auto &l : layers) {
		w.writeFloatBits(l.rect.origin.x);
		w.writeFloatBits(l.rect.origin.y);
		w.writeFloatBits(l.rect.size.width);
		w.writeFloatBits(l.rect.size.height);
		w.writeU8(uint8_t(toInt(l.cursor)));
		// Explicit padding between `cursor` and `flags`.
		w.writeZero(3);
		w.writeU32(uint32_t(toInt(l.flags)));
	}
}

bool deserializeWindowLayers(BytesView payload, uint64_t &outWindowId,
		sprt::window::Vector<sprt::window::WindowLayer> &out) {
	BytesViewNetwork in(payload.data(), payload.size());
	uint16_t recordSize = 0;
	uint32_t count = 0;
	if (!readBatchHeader(in, outWindowId, recordSize, count, kWindowLayerRecordSize)) {
		return false;
	}

	for (uint32_t i = 0; i < count; ++i) {
		auto record = in.readBytes<sprt::endian::network>(recordSize);
		BytesViewNetwork r(record.data(), record.size());

		sprt::window::WindowLayer l;
		l.rect.origin.x = readFloatBits(r);
		l.rect.origin.y = readFloatBits(r);
		l.rect.size.width = readFloatBits(r);
		l.rect.size.height = readFloatBits(r);
		l.cursor = sprt::window::WindowCursor(r.readUnsigned());
		r.readUnsigned16();
		r.readUnsigned(); // the three padding bytes
		l.flags = sprt::window::WindowLayerFlags(r.readUnsigned32());
		out.emplace_back(l);
	}
	return true;
}

} // namespace stappler::xenolith::remote
