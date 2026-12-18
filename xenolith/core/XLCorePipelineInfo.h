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

#ifndef XENOLITH_CORE_XLCOREPIPELINEINFO_H_
#define XENOLITH_CORE_XLCOREPIPELINEINFO_H_

#include "XLCore.h"
#include "XLCoreEnum.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

static constexpr auto EmptyTextureName = "org.xenolith.EmptyImage";
static constexpr auto SolidTextureName = "org.xenolith.SolidImage";
static constexpr auto EmptyBufferName = "org.xenolith.EmptyBuffer";

/**
 * ColorMode defines how to map texture color to shader color representation
 *
 * In Solid mode, texture color will be sent directly to shader
 * In Custom mode, you can define individual mapping for each channel
 *
 * (see ComponentMapping)
 */
struct SP_PUBLIC ColorMode {
	static const ColorMode SolidColor;
	static const ColorMode IntensityChannel;
	static const ColorMode AlphaChannel;

	enum Mode {
		Solid,
		Custom
	};

	uint32_t mode : 4;
	uint32_t r	  : 7;
	uint32_t g	  : 7;
	uint32_t b	  : 7;
	uint32_t a	  : 7;

	ColorMode() : mode(Solid), r(0), g(0), b(0), a(0) { }
	ColorMode(ComponentMapping r, ComponentMapping g, ComponentMapping b, ComponentMapping a)
	: mode(Custom)
	, r(stappler::toInt(r))
	, g(stappler::toInt(g))
	, b(stappler::toInt(b))
	, a(stappler::toInt(a)) { }

	ColorMode(ComponentMapping color, ComponentMapping a)
	: mode(Custom)
	, r(stappler::toInt(color))
	, g(stappler::toInt(color))
	, b(stappler::toInt(color))
	, a(stappler::toInt(a)) { }

	ColorMode(const ColorMode &) = default;
	ColorMode(ColorMode &&) = default;
	ColorMode &operator=(const ColorMode &) = default;
	ColorMode &operator=(ColorMode &&) = default;

	bool operator==(const ColorMode &n) const = default;
	bool operator!=(const ColorMode &n) const = default;

	Mode getMode() const { return Mode(mode); }
	ComponentMapping getR() const { return ComponentMapping(r); }
	ComponentMapping getG() const { return ComponentMapping(g); }
	ComponentMapping getB() const { return ComponentMapping(b); }
	ComponentMapping getA() const { return ComponentMapping(a); }

	uint32_t toInt() const { return *(uint32_t *)this; }
	operator uint32_t() const { return *(uint32_t *)this; }
};

// uint32_t-sized blend description
struct SP_PUBLIC BlendInfo {
	uint32_t enabled   : 4;
	uint32_t srcColor  : 4;
	uint32_t dstColor  : 4;
	uint32_t opColor   : 4;
	uint32_t srcAlpha  : 4;
	uint32_t dstAlpha  : 4;
	uint32_t opAlpha   : 4;
	uint32_t writeMask : 4;

	BlendInfo()
	: enabled(0)
	, srcColor(toInt(BlendFactor::One))
	, dstColor(toInt(BlendFactor::OneMinusSrcAlpha))
	, opColor(toInt(BlendOp::Add))
	, srcAlpha(toInt(BlendFactor::One))
	, dstAlpha(toInt(BlendFactor::OneMinusSrcAlpha))
	, opAlpha(toInt(BlendOp::Add))
	, writeMask(toInt(ColorComponentFlags::All)) { }

	BlendInfo(BlendFactor src, BlendFactor dst, BlendOp op = BlendOp::Add,
			ColorComponentFlags flags = ColorComponentFlags::All)
	: enabled(1)
	, srcColor(toInt(src))
	, dstColor(toInt(dst))
	, opColor(toInt(op))
	, srcAlpha(toInt(src))
	, dstAlpha(toInt(dst))
	, opAlpha(toInt(op))
	, writeMask(toInt(flags)) { }

	BlendInfo(BlendFactor srcColor, BlendFactor dstColor, BlendOp opColor, BlendFactor srcAlpha,
			BlendFactor dstAlpha, BlendOp opAlpha,
			ColorComponentFlags flags = ColorComponentFlags::All)
	: enabled(1)
	, srcColor(toInt(srcColor))
	, dstColor(toInt(dstColor))
	, opColor(toInt(opColor))
	, srcAlpha(toInt(srcAlpha))
	, dstAlpha(toInt(dstAlpha))
	, opAlpha(toInt(opAlpha))
	, writeMask(toInt(flags)) { }

	bool operator==(const BlendInfo &other) const = default;
	bool operator!=(const BlendInfo &other) const = default;

	bool isEnabled() const { return enabled != 0; }
};

struct SP_PUBLIC DepthInfo {
	uint32_t writeEnabled : 4;
	uint32_t testEnabled  : 4;
	uint32_t compare	  : 24; // gl::CompareOp

	DepthInfo() : writeEnabled(0), testEnabled(0), compare(0) { }

	DepthInfo(bool write, bool test, CompareOp compareOp)
	: writeEnabled(write ? 1 : 0), testEnabled(test ? 1 : 0), compare(toInt(compareOp)) { }

	bool operator==(const DepthInfo &other) const = default;
	bool operator!=(const DepthInfo &other) const = default;
};

// Face culling, depth bias and depth clamp. All zeros is the state every pipeline had before it
// existed (no culling, counter-clockwise front faces, no bias, no clamp), so a material that does
// not set it keeps its bytes.
struct SP_PUBLIC RasterizationInfo {
	CullMode cullMode = CullMode::None;
	FrontFace frontFace = FrontFace::CounterClockwise;
	uint8_t depthBiasEnabled = 0;
	uint8_t depthClampEnabled = 0;
	float depthBiasConstant = 0.0f; // in the depth format's minimal resolvable steps
	float depthBiasSlope = 0.0f; // times the polygon's depth slope
	float depthBiasClamp = 0.0f; // the largest bias applied; 0 - unclamped

	RasterizationInfo() = default;

	RasterizationInfo(CullMode cull, FrontFace face = FrontFace::CounterClockwise)
	: cullMode(cull), frontFace(face) { }

	// a negative bias moves depth toward the camera when depth grows away from it
	RasterizationInfo &setDepthBias(float constant, float slope, float clamp = 0.0f) {
		depthBiasEnabled = 1;
		depthBiasConstant = constant;
		depthBiasSlope = slope;
		depthBiasClamp = clamp;
		return *this;
	}

	RasterizationInfo &setDepthClamp(bool value) {
		depthClampEnabled = value ? 1 : 0;
		return *this;
	}

	bool operator==(const RasterizationInfo &other) const = default;
	bool operator!=(const RasterizationInfo &other) const = default;
};

// hashed and sent over the wire as raw bytes within PipelineMaterialInfo: no padding
static_assert(sizeof(RasterizationInfo) == 16, "RasterizationInfo should have no padding");

struct SP_PUBLIC DepthBounds {
	bool enabled = false;
	float min = 0.0f;
	float max = 0.0f;

	bool operator==(const DepthBounds &other) const = default;
	bool operator!=(const DepthBounds &other) const = default;
};

struct SP_PUBLIC StencilInfo {
	StencilOp fail = StencilOp::Keep;
	StencilOp pass = StencilOp::Keep;
	StencilOp depthFail = StencilOp::Keep;
	CompareOp compare = CompareOp::Never;
	uint32_t compareMask = 0;
	uint32_t writeMask = 0;
	uint32_t reference = 0;

	friend bool operator==(const StencilInfo &l, const StencilInfo &r) = default;
	friend bool operator!=(const StencilInfo &l, const StencilInfo &r) = default;
};

using LineWidth = ValueWrapper<float, class LineWidthFlag>;

// Pipelines of one material state can still differ by their fragment program; the value
// selects the program family, and zero is the common material one every existing request keeps
enum class PipelineVariant : uint32_t {
	Default = 0,
	ParticleQuadMask = 1,

	// The frame distortion pair, Particle-52: the shift draw that fetches the settled frame
	// at the displaced coordinate and the composite draw that blends the intermediate back.
	// No material resolves to them - a distorted emitter's own span is routed by the pass,
	// not by its material - the variant only keeps the pair out of every existing match.
	ParticleDistort = 2,

	// The HDR world's own material twins, Vfx-2: the scene subpass's blend pairs pointed at
	// the world's floating-point target, bound by the pass's own walk the way the distortion
	// pair's composite is. No material resolves to them - a posted emitter's own span is
	// routed by the pass - the variant only keeps the twins out of every existing match.
	ParticlePost = 3,
};

class SP_PUBLIC PipelineMaterialInfo {
public:
	PipelineMaterialInfo();
	PipelineMaterialInfo(const PipelineMaterialInfo &) = default;
	PipelineMaterialInfo &operator=(const PipelineMaterialInfo &) = default;

	template <typename T, typename... Args,
			typename = sprt::enable_if_t<sprt::negation_v<sprt::is_same<T, PipelineMaterialInfo>>> >
	PipelineMaterialInfo(T &&t, Args &&...args) : PipelineMaterialInfo() {
		setup(sprt::forward<T>(t));
		setup(sprt::forward<Args>(args)...);
	}

	void setBlendInfo(const BlendInfo &);
	void setDepthInfo(const DepthInfo &);
	void setDepthBounds(const DepthBounds &);
	void enableStencil(const StencilInfo &);
	void enableStencil(const StencilInfo &front, const StencilInfo &back);
	void disableStancil();
	void setLineWidth(float);
	void setImageViewType(ImageViewType);
	void setRasterizationInfo(const RasterizationInfo &);
	void setVariant(PipelineVariant);

	const BlendInfo &getBlendInfo() const { return blend; }
	const DepthInfo &getDepthInfo() const { return depth; }
	const DepthBounds &getDepthBounds() const { return bounds; }

	bool isStancilEnabled() const { return stencil; }
	const StencilInfo &getStencilInfoFront() const { return front; }
	const StencilInfo &getStencilInfoBack() const { return back; }

	float getLineWidth() const { return lineWidth; }

	ImageViewType getImageViewType() const { return imageViewType; }

	const RasterizationInfo &getRasterizationInfo() const { return raster; }
	PipelineVariant getVariant() const { return variant; }

	bool operator==(const PipelineMaterialInfo &tmp2) const {
		return this->blend == tmp2.blend && this->depth == tmp2.depth && this->bounds == tmp2.bounds
				&& this->stencil == tmp2.stencil
				&& (!this->stencil || (this->front == tmp2.front && this->back == tmp2.back))
				&& this->lineWidth == tmp2.lineWidth && this->imageViewType == tmp2.imageViewType
				&& this->raster == tmp2.raster && this->variant == tmp2.variant;
	}

	bool operator!=(const PipelineMaterialInfo &tmp2) const {
		return this->blend != tmp2.blend || this->depth != tmp2.depth || this->bounds != tmp2.bounds
				|| this->stencil != tmp2.stencil
				|| (this->stencil && (this->front != tmp2.front || this->back != tmp2.back))
				|| this->lineWidth != tmp2.lineWidth || this->imageViewType != tmp2.imageViewType
				|| this->raster != tmp2.raster || this->variant != tmp2.variant;
	}

	size_t hash() const { return sprt::hashSize((const char *)this, sizeof(PipelineMaterialInfo)); }

	String data() const;
	String description() const;

protected:
	void _setup(const BlendInfo &);
	void _setup(const DepthInfo &);
	void _setup(const DepthBounds &);
	void _setup(const StencilInfo &);
	void _setup(LineWidth);
	void _setup(ImageViewType);
	void _setup(const RasterizationInfo &);
	void _setup(PipelineVariant);

	template <typename T>
	void setup(T &&t) {
		_setup(sprt::forward<T>(t));
	}

	template <typename T, typename... Args>
	void setup(T &&t, Args &&...args) {
		setup(sprt::forward<T>(t));
		setup(sprt::forward<Args>(args)...);
	}

	void setup() { }

	BlendInfo blend;
	DepthInfo depth;
	DepthBounds bounds;
	StencilInfo front;
	StencilInfo back;
	uint32_t stencil = 0;
	float lineWidth = 0.0f; // 0.0f - draw triangles, < 0.0f - points,  > 0.0f - lines with width
	ImageViewType imageViewType = ImageViewType::ImageView1D;

	// data() slices the prefix by the sizes of its parts
	RasterizationInfo raster;
	PipelineVariant variant = PipelineVariant::Default;
};

} // namespace stappler::xenolith::core

#endif /* XENOLITH_CORE_XLCOREPIPELINEINFO_H_ */
