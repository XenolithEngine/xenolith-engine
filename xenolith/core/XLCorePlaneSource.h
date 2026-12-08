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

#ifndef XENOLITH_CORE_XLCOREPLANESOURCE_H_
#define XENOLITH_CORE_XLCOREPLANESOURCE_H_

#include "XLCoreInputTrace.h"
#include "XLCoreObject.h"

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

class Loop;

/* A WINDOW'S IMAGES AS A PLANE: what a compositor in the same process reads.

A virtual window renders into a pseudo-swapchain; every image it presents is PUBLISHED here as a
PlaneFrame, and the slot it lives in stays out of the ring for as long as anybody holds that frame.
That is the whole contract:

* `PlaneSource::getLatest()` is the newest finished frame, and holding the Rc is what keeps its
  slot from being drawn into again. A compositor takes it for a frame of its own and lets it go
  when that frame is done - several compositor frames can hold different images at once.
* A frame is published only when it is readable: on Vulkan, after its layout moved from
  PresentSrc to ShaderReadOnly (a device task), on the CPU backend at once.
* Letting go is what returns the slot: the backend moves the image back to PresentSrc (Vulkan) and
  only then unpins it, so the application never draws into an image that is still being read.
* Readers on the device take a lock on the frame: sampling shares it, a copy that changes the
  layout takes it alone, so a screenshot never moves the layout under a compositor frame.

The source belongs to the window, not to a swapchain: a resize replaces the swapchain and its slot
table, and a frame of the old generation is still valid - it holds its image - until released. */

// Which slots of ONE swapchain generation are held by readers. Thread-safe: slots are pinned by the
// presentation thread and unpinned from wherever the last reader let go.
class SP_PUBLIC PlaneSlotTable : public Ref {
public:
	virtual ~PlaneSlotTable() = default;

	bool init(uint32_t slotCount);

	// False if the slot is out of range or already pinned.
	bool pin(uint32_t slot);
	void unpin(uint32_t slot);

	bool isPinned(uint32_t slot) const;
	Vector<uint32_t> getPinned() const;

	uint32_t getSlotCount() const;

	// The swapchain this table belongs to is gone. A frame released afterwards returns nothing to a
	// ring - there is none - and its image is simply dropped.
	void retire();
	bool isRetired() const;

	// A reader's own view of a slot's image; the swapchain's views die with it, this one lives as
	// long as the generation. A retired table keeps no views.
	Rc<ImageView> getView(uint32_t slot) const;
	void setView(uint32_t slot, Rc<ImageView> &&);

protected:
	mutable sprt::mutex _mutex;
	Vector<bool> _pinned;
	Vector<Rc<ImageView>> _views;
	bool _retired = false;
};

class PlaneFrame;

enum class PlaneFrameAccess : uint8_t {
	// reads that keep the image's layout (sampling); any number at once
	Shared,
	// a read that changes the layout (a copy); waits for the shared readers, and new ones wait for it
	Exclusive,
};

// A granted lock on a frame; dropping it lets the next waiter in. Holds the frame.
class SP_PUBLIC PlaneFrameLock : public Ref {
public:
	virtual ~PlaneFrameLock();

	bool init(NotNull<PlaneFrame>, PlaneFrameAccess, NotNull<Loop>);

	PlaneFrame *getFrame() const { return _frame; }
	PlaneFrameAccess getAccess() const { return _access; }

protected:
	Rc<PlaneFrame> _frame;
	Rc<Loop> _loop;
	PlaneFrameAccess _access = PlaneFrameAccess::Shared;
};

// One published image. The backend's release runs when the last reference goes away, on whatever
// thread that is; it is expected to hop to the presentation thread itself.
class SP_PUBLIC PlaneFrame : public Ref {
public:
	using ReleaseCallback = Function<void()>;

	virtual ~PlaneFrame();

	using LockCallback = Function<void(Rc<PlaneFrameLock> &&)>;

	bool init(uint64_t serial, uint32_t slot, Rc<ImageObject> &&, Rc<PlaneSlotTable> &&,
			ReleaseCallback &&);

	// Increases with every published frame of the window, across swapchain generations.
	uint64_t getSerial() const { return _serial; }

	// The slot of the swapchain generation the frame was drawn in.
	uint32_t getSlot() const { return _slot; }

	ImageObject *getImage() const { return _image; }
	Extent2 getExtent() const;

	// The slots of the generation the frame was drawn in; null if the backend keeps none.
	PlaneSlotTable *getSlotTable() const { return _slots; }

	// FrameRequest::getContentClock of the frame drawn, 0 - unknown
	void setContentClock(uint64_t val) { _contentClock = val; }
	uint64_t getContentClock() const { return _contentClock; }
	void setInputTrace(Rc<InputTraceBatch> trace) { _inputTrace = sp::move(trace); }
	const Rc<InputTraceBatch> &getInputTrace() const { return _inputTrace; }

	void setTracePublished(uint64_t value) { _tracePublished = value; }
	uint64_t getTracePublished() const { return _tracePublished; }
	void setRemote(bool value) { _remote = value; }
	bool isRemote() const { return _remote; }
	void setPresentLayout() { _presentLayout = true; }
	bool isPresentLayout() const { return _presentLayout; }
	void setVideoSerial(uint64_t serial) { _videoSerial = serial; }
	uint64_t getVideoSerial() const { return _videoSerial; }

	// What differs from the frame of the previous serial, in the frame's pixels. Full unless the
	// backend knows: an empty list that is not full is the same picture.
	void setDamage(SpanView<URect> rects, bool full);
	SpanView<URect> getDamage() const { return _damage; }
	bool isDamageFull() const { return _damageFull; }

	// Protected by the exclusive frame lock.
	uint64_t getShadowContent() const { return _shadowContent; }
	void setShadowContent(uint64_t image) { _shadowContent = image; }

	// On the loop thread: `cb` gets the lock once it is granted - at once, or later on the loop
	// thread, when the readers ahead of it let go. Waiters are served in order.
	void lock(PlaneFrameAccess, NotNull<Loop>, LockCallback &&cb);
	Rc<PlaneFrameLock> tryLockExclusive(NotNull<Loop>);
	Rc<PlaneFrameLock> tryLockShared(NotNull<Loop>);

protected:
	friend class PlaneFrameLock;
	friend class Loop;

	size_t cancelLocks(Loop &);

	struct LockRequest {
		PlaneFrameAccess access;
		Rc<Loop> loop;
		LockCallback callback;
	};

	void unlock(PlaneFrameAccess);

	// Grants what the state allows, in order; returns the granted requests to call out of the lock.
	Vector<LockRequest> acquireGranted();

	uint64_t _serial = 0;
	uint64_t _contentClock = 0;
	uint64_t _videoSerial = 0;
	uint64_t _shadowContent = maxOf<uint64_t>();
	Rc<InputTraceBatch> _inputTrace;
	uint64_t _tracePublished = 0;
	Vector<URect> _damage;
	bool _damageFull = true;
	bool _remote = false;
	bool _presentLayout = false;
	uint32_t _slot = 0;
	Rc<ImageObject> _image;
	Rc<PlaneSlotTable> _slots;
	ReleaseCallback _release;

	sprt::mutex _lockMutex;
	Vector<LockRequest> _lockQueue;
	uint32_t _sharedLocks = 0;
	bool _exclusiveLock = false;
};

// A window's published frames: the latest one, and a notification when a newer one is ready.
class SP_PUBLIC PlaneSource : public Ref {
public:
	// Called on the presentation thread with each newly published frame.
	using Listener = Function<void(NotNull<PlaneFrame>)>;

	virtual ~PlaneSource() = default;

	bool init();

	// The newest readable frame, or null before the first one. Any thread.
	Rc<PlaneFrame> getLatest() const;

	// Set and called on the presentation thread.
	void setListener(Listener &&);

	// Presentation thread. A frame older than the latest one - device tasks can finish out of
	// order - is dropped at once, which releases it.
	void publish(Rc<PlaneFrame> &&);

	// Drop the latest frame (the window is going away).
	void clear();

	// The serial the next published frame gets. Presentation thread.
	uint64_t acquireSerial();

	// The slots of the current swapchain generation. Set by the swapchain as it is created.
	void setSlotTable(Rc<PlaneSlotTable> &&);
	Rc<PlaneSlotTable> getSlotTable() const;

	uint64_t getPublishedCount() const;

	// The union of what changed from frame `from` to frame `to` (serials), in the window's pixels.
	// False when it is not known for every frame between them, or one of them changed whole.
	bool getDamage(uint64_t from, uint64_t to, Vector<URect> &out) const;

protected:
	struct DamageRecord {
		uint64_t serial = 0;
		Vector<URect> rects;
		bool full = true;
	};

	static constexpr uint32_t DamageHistory = 16;

	mutable sprt::mutex _mutex;
	DamageRecord _history[DamageHistory];
	Rc<PlaneFrame> _latest;
	Rc<PlaneSlotTable> _slots;
	Listener _listener;
	uint64_t _nextSerial = 1;
	uint64_t _published = 0;
};

} // namespace stappler::xenolith::core

#endif // XENOLITH_CORE_XLCOREPLANESOURCE_H_
