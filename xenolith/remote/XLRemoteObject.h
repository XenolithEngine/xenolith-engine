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

#ifndef XENOLITH_REMOTE_XLREMOTEOBJECT_H_
#define XENOLITH_REMOTE_XLREMOTEOBJECT_H_

#include <sprt/runtime/window/interface.h>

#include "XLCommon.h"
#include "XLCoreObject.h"
#include "XLCoreRenderSession.h"
#include "XLCoreDynamicImage.h"
#include "XLCoreTextureSet.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::remote {

// Thin client-side gAPI handles.
//
// On the server a compiled core::Queue/core::Resource holds backend (vk::*) objects whose native
// handles are process-local and cannot cross the wire. The client mirror replaces each with one of
// the thin handles below: a subclass of the matching core:: gAPI base that carries only the
// server-assigned object id (stored in ObjectData::handle) plus the relevant info struct. These are
// constructed without a core::Device (Object::init is bypassed; device/callback stay null so the
// destructor's invalidate() is a no-op), and they perform no GPU work -- they keep the client's
// queue/resource graph structurally complete and let it reference objects by id.

// Read the server object id back from any handle minted here (0 if none).
SP_PUBLIC uint64_t getRemoteObjectId(const core::Object &);

class SP_PUBLIC Image : public core::ImageObject {
public:
	virtual ~Image();
	bool init(uint64_t id, const core::ImageInfoData &);
};

class SP_PUBLIC Buffer : public core::BufferObject {
public:
	virtual ~Buffer();
	bool init(uint64_t id, const core::BufferInfo &);
};

class SP_PUBLIC ImageView : public core::ImageView {
public:
	virtual ~ImageView();
	bool init(uint64_t id, const Rc<core::ImageObject> &image, const core::ImageViewInfo &);
};

class SP_PUBLIC Sampler : public core::Sampler {
public:
	virtual ~Sampler();
	bool init(uint64_t id, const core::SamplerInfo &);
};

class SP_PUBLIC Shader : public core::Shader {
public:
	virtual ~Shader();
	bool init(uint64_t id, core::ProgramStage stage);
};

class SP_PUBLIC GraphicPipeline : public core::GraphicPipeline {
public:
	virtual ~GraphicPipeline();
	bool init(uint64_t id);
};

class SP_PUBLIC ComputePipeline : public core::ComputePipeline {
public:
	virtual ~ComputePipeline();
	bool init(uint64_t id, uint32_t localX, uint32_t localY, uint32_t localZ);
};

class SP_PUBLIC RenderPass : public core::RenderPass {
public:
	virtual ~RenderPass();
	bool init(uint64_t id, core::PassType type, uint64_t index);
};

class SP_PUBLIC TextureSetLayout : public core::TextureSetLayout {
public:
	virtual ~TextureSetLayout();
	bool init(uint64_t id, uint32_t imageCount, uint32_t samplersCount);
};

// Server-side object id table. Assigns a monotonic uint64 id to each distinct gAPI object during
// encode and keeps it alive so the client can later reference objects by id (the server resolves the
// id back to the real object). id 0 == null.
class SP_PUBLIC ObjectRegistry : public Ref {
public:
	struct SharedQueueInfo {
		Rc<core::Queue> queue;
		HashMap<const core::MaterialAttachment *, Rc<core::MaterialSet>> materials;
		// The gAPI objects this queue's encoding minted, so they can be released with it. See
		// QueueScope.
		Vector<uint64_t> objects;
	};

	// Sessions are the server's ids for its connected clients; 0 is none.
	struct SharedWindowInfo {
		core::RenderServerChannel *window = nullptr;
		Vector<uint64_t> queues;
		uint64_t assignedSession = 0; // only this session may see and take the window
		uint64_t ownerSession = 0; // the session serving the window's frames
		uint64_t creatorSession = 0; // the session that asked for this window (0: a server window)
		uint32_t creatorSerial = 0; // its CreateWindow serial, echoed in that session's announce
	};

	virtual ~ObjectRegistry();

	void shareWindow(core::RenderServerChannel *, SpanView<core::Queue *>,
			const HashMap<const core::MaterialAttachment *, Rc<core::MaterialSet>> &materials);

	uint64_t share(core::RenderServerChannel *);
	uint64_t share(core::Queue *);
	uint64_t share(core::Object *);
	uint64_t share(const Rc<core::Object> &o) { return share(o.get()); }

	// Re-point a stable id to a new gAPI object. Used for a DynamicImage atlas whose backing ImageObject
	// is replaced on every update (new pointer, same forced index): pinning keeps a constant wire id
	// across instances so a dynamic material's encoded image identity does not change. Drops any previous
	// object bound to `id` and any previous id bound to `obj`.
	void pinObject(core::Object *obj, uint64_t id);

	uint64_t attachMaterials(NotNull<core::MaterialSet>);

	/* While one of these is alive, every gAPI object newly shared is recorded as belonging to
	`queueId` and is released when that queue is (see drop(RenderServerChannel *)).

	Without it a server that opens and closes windows -- which is what a client asking for one
	does -- accumulates a queue's worth of objects per window, for as long as it listens. Objects
	shared outside a scope (the font atlas image) stay until the registry is cleared, which is what
	they need: they outlive any one queue. */
	struct SP_PUBLIC QueueScope {
		QueueScope(ObjectRegistry &, uint64_t queueId);
		~QueueScope();

		ObjectRegistry &registry;
		uint64_t previous = 0;
	};

	uint64_t get(core::RenderServerChannel *) const;
	uint64_t get(core::Queue *) const;
	uint64_t get(core::Object *) const;

	// Drop the window and the queues nothing else references. A queue can serve two windows (see
	// claimWindow), so one is released only when no remaining window lists it.
	void drop(core::RenderServerChannel *);
	void drop(core::Queue *);
	void drop(core::Object *);

	core::Object *resolveObject(uint64_t) const;
	const SharedQueueInfo *resolveQueue(uint64_t) const;
	core::RenderServerChannel *resolveWindow(uint64_t) const;

	size_t size() const { return _objectById.size(); }
	void clear();

	uint64_t allocateId() { return _next++; }

	const Map<uint64_t, SharedWindowInfo> &getWindows() const { return _windowById; }
	const Map<uint64_t, Rc<core::Object>> &getObjects() const { return _objectById; }

	// A window is visible to the session that owns it; one without an owner, to every session when
	// unassigned and to its assigned session otherwise.
	bool isWindowVisible(uint64_t windowId, uint64_t session) const;

	// A window the session owns or created. Visibility is not ownership: pixels, layers and control
	// of an offered (unclaimed) window stay with the server until a client takes it over.
	bool isWindowOwned(uint64_t windowId, uint64_t session) const;

	// A queue is visible through any window visible to the session that uses it.
	bool isQueueVisible(uint64_t queueId, uint64_t session) const;

	// The session takes the window. Refused when the window is not visible to it, or when one of the
	// window's queues serves a window owned by another session: materials belong to the queue, so
	// two clients would overwrite each other's.
	bool claimWindow(uint64_t windowId, uint64_t session);

	// Reserve a window for one session (0 lifts the reservation). An owner keeps the window until it
	// leaves. False for an unknown window.
	bool assignWindow(uint64_t windowId, uint64_t session);

	// Remember that `session` asked for this window with request `serial`; the announce echoes the
	// serial back to that session so it can tell which of its requests the window answers.
	bool setWindowCreator(uint64_t windowId, uint64_t session, uint32_t serial);

	// A session left: its windows lose their owner, and windows reserved for it are open to all
	// again. Returns the ids of the windows it owned.
	Vector<uint64_t> releaseSession(uint64_t session);

protected:
	uint64_t _next = 1;
	Map<core::Object *, uint64_t> _objectByPtr;
	Map<uint64_t, Rc<core::Object>> _objectById;

	// The queue whose encoding is running, if any (see QueueScope).
	uint64_t _queueScope = 0;

	Map<core::Queue *, uint64_t> _queueByPtr;
	Map<uint64_t, SharedQueueInfo> _queueById;

	Map<core::RenderServerChannel *, uint64_t> _windowByPtr;
	Map<uint64_t, SharedWindowInfo> _windowById;
};

// Client-side factory: mints a thin handle for a server object id (info comes from the wire) and
// caches id -> handle so repeated references in the same stream resolve to the same handle. The
// reverse map serves client -> server id-referenced commands. id 0 == null.
class SP_PUBLIC ObjectFactory : public Ref {
public:
	virtual ~ObjectFactory() { clear(); }

	core::Queue *makeQueue(uint64_t id, core::Queue &, BytesView);

	core::ImageObject *makeImage(uint64_t id, const core::ImageInfoData &);
	core::BufferObject *makeBuffer(uint64_t id, const core::BufferInfo &);
	core::ImageView *makeImageView(uint64_t id, const Rc<core::ImageObject> &,
			const core::ImageViewInfo &);
	core::Sampler *makeSampler(uint64_t id, const core::SamplerInfo &);
	core::Shader *makeShader(uint64_t id, core::ProgramStage);
	core::GraphicPipeline *makeGraphicPipeline(uint64_t id);
	core::ComputePipeline *makeComputePipeline(uint64_t id, uint32_t x, uint32_t y, uint32_t z);
	core::RenderPass *makeRenderPass(uint64_t id, core::PassType, uint64_t index);
	core::TextureSetLayout *makeTextureSetLayout(uint64_t id, uint32_t imageCount,
			uint32_t samplersCount);

	core::Object *resolveObject(uint64_t) const;
	core::Queue *resolveQueue(uint64_t id) const;

	// Map a gAPI image object id back to the resource ImageData that wraps it. Material images on the
	// mirror reference an image by the object id; FrameContext::getMaterialInfo needs the ImageData
	// (`it.image->image->getIndex()`), so the resource decode registers id -> ImageData here.
	void registerImageData(uint64_t id, const core::ImageData *d) {
		if (id && d) {
			_imageDataById.emplace(id, d);
		}
	}
	const core::ImageData *resolveImageData(uint64_t id) const {
		auto it = _imageDataById.find(id);
		return (it != _imageDataById.end()) ? it->second : nullptr;
	}

	void registerDynamicImage(uint64_t id, const Rc<core::DynamicImageInstance> &instance) {
		_dynamicImages[id] = instance;
		registerImageData(id, &instance->data);
	}
	Rc<core::DynamicImageInstance> resolveDynamicImage(uint64_t id) const {
		auto it = _dynamicImages.find(id);
		return it == _dynamicImages.end() ? nullptr : it->second;
	}
	void forgetImage(uint64_t id) {
		_dynamicImages.erase(id);
		for (auto it = _objectById.begin(); it != _objectById.end();) {
			auto view = dynamic_cast<core::ImageView *>(it->second.get());
			if (view && view->getImage() && getRemoteObjectId(*view->getImage()) == id) {
				it = _objectById.erase(it);
			} else { ++it; }
		}
		_imageDataById.erase(id);
		_objectById.erase(id);
	}
	size_t size() const { return _objectById.size(); }
	void clear();

protected:
	Map<uint64_t, Rc<core::Object>> _objectById;
	Map<uint64_t, Rc<core::Queue>> _queueById;
	Map<uint64_t, const core::ImageData *> _imageDataById;
	Map<uint64_t, Rc<core::DynamicImageInstance>> _dynamicImages;
};

} // namespace stappler::xenolith::remote

#endif /* XENOLITH_REMOTE_XLREMOTEOBJECT_H_ */
