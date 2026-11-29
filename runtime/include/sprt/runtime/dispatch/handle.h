/**
 Copyright (c) 2025 Stappler LLC <admin@stappler.dev>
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

#ifndef RUNTIME_INCLUDE_SPRT_RUNTIME_DISPATCH_HANDLE_H_
#define RUNTIME_INCLUDE_SPRT_RUNTIME_DISPATCH_HANDLE_H_

#include <sprt/runtime/dispatch/queue.h>

namespace sprt::dispatch {

class Queue;
struct QueueData;
struct HandleClass;
struct PerformEngine;

class SPRT_API alignas(32) Handle : public Ref {
public:
#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ > 8
	static constexpr size_t DataSize = 128;
#else
	static constexpr size_t DataSize = 40;
#endif

	static inline bool isValidCancelStatus(Status st) {
		return st == Status::Done || (st != Status::Declined && !isSuccessful(st));
	}

	virtual ~Handle();

	Handle();

	bool init(HandleClass *, CompletionHandle<void> &&);

	void setUserdata(Ref *ref) { _userdata = ref; }
	Ref *getUserdata() const { return _userdata; }

	// Initially, handle in Pending state
	// When handle run within queue - it's on Ok state
	// When handle completes it's execution, it's on Done state
	// When handle's execution were suspended (like on graceful wakeup) - it's on Suspended state
	// When handle is paused - it's on Declined state
	Status getStatus() const { return _status; }

	// Timeline is monotonically increased in each suspend/resume cycle for internal synchronization
	uint32_t getTimeline() const { return _timeline; }

	const HandleClass *getClass() const { return _class; }

	bool isResumable() const;

	// Pause handle's execution, handle should be resumable
	// You need to cancel paused handle in order to really stop and release it
	Status pause();

	// Resume handle's execution
	Status resume();

	// Cancel handle operation (performed asynchronically)
	// Returns:
	// Status::ErrorInvalidArguemnt - on error
	// Status::ErrorAlreadyPerformed - handle is not running
	// Status::ErrorNotPermitted - handle is not suspendable, only Queue can stop it
	// Status::ErrorCancelled - handle was reset to continue running by CompletionHandle
	// Status::Ok - cancel request was scheduled on queue
	Status cancel(Status = Status::ErrorCancelled, uint32_t value = 0);

protected:
	friend class Queue;
	friend struct QueueData;
	friend struct HandleClass;

#if ANDROID
	friend struct ALooperData;
#endif

	Status run();
	Status suspend();

	Status prepareRearm();
	Status prepareDisarm();

	void sendCompletion(uint32_t value, Status);
	bool finalize(uint32_t value, Status);

	bool reset();

	// Platform data block: each backend placement-constructs its own POD
	// "Source" struct here. Contract enforced at every construction site with
	// `static_assert(sizeof(XxxSource) <= DataSize && is_standard_layout)`; such
	// structs hold fds/pointers/callbacks, so alignof(void*) is sufficient. A
	// backend needing stronger alignment must raise this alignment to match.
	alignas(void *) uint8_t _data[DataSize];

	HandleClass *_class = nullptr;
	CompletionHandle<void> _completion;
	Status _status = Status::Pending;
	uint32_t _timeline = 0;
	Rc<Ref> _userdata;
};

class SPRT_API PollHandle : public Handle {
public:
	virtual ~PollHandle() = default;

	virtual NativeHandle getNativeHandle() const = 0;

	virtual bool reset(PollFlags) = 0;

protected:
	friend struct SocketState;
	bool _keepPollingOnError = false;
};

class SPRT_API TimerHandle : public Handle {
public:
	static constexpr uint32_t Infinite = TimerInfo::Infinite;

	virtual ~TimerHandle() = default;

	// Some timers can not be reset with some other params
	// like, URing-native timer can only be oneshot or infinite timer
	// If 'completion' is not specified - it stays the same
	// If 'completion' is specified - userdata will be cleared
	//
	// Be careful, when resetting timers with Function callback
	//  - this callback will become invalid when new 'completion' set
	virtual bool reset(TimerInfo &&) = 0;
};

// Handle representing a spawned child process (see Looper::spawnProcess).
// The handle's completion fires once, when the process exits, with the exit
// code in the completion `value`. getNativeHandle() returns the OS exit-wait
// primitive (pidfd on Linux, process HANDLE on Windows, -1 where the pid is
// carried internally). A separate internal reader sub-handle delivers the
// process output to the ProcessInfo::reader callback.
class SPRT_API ProcessHandle : public PollHandle {
public:
	virtual ~ProcessHandle() = default;

	// Exit code of the finished process, valid once the handle completes
	// (getStatus() == Status::Done). 128 + signal number if the process was
	// terminated by a signal; -1 while still running or if unknown.
	int getExitCode() const { return _exitCode; }

	// true while the process is still running (handle has not completed)
	bool isRunning() const { return getStatus() == Status::Ok; }

	// Process handles are not re-armable
	virtual bool reset(PollFlags) override { return false; }

protected:
	int _exitCode = -1;
};

// Handle representing an asynchronous file-operation channel (see
// Looper::readFile / Looper::writeFile). A single FileHandle owns (when opened
// from a path) or borrows (when adopting a caller's fd) one file descriptor and
// runs a queue of read/write operations strictly sequentially. Each operation
// reports completion through its own callback; reader callbacks and completions
// fire on the looper thread. The handle stays alive while it has queued or
// in-flight operations and finalizes (closing an owned fd) once its queue drains.
class SPRT_API FileHandle : public Handle {
public:
	virtual ~FileHandle() = default;

	// The fd the handle operates on; -1 once an owned fd has been closed.
	virtual NativeHandle getNativeHandle() const = 0;

	// true while at least one operation is queued or in flight
	bool isBusy() const;

	// Append a new operation to this handle's serial queue; it runs after all
	// currently queued/in-flight operations on the same open file. `reader`
	// receives read chunks; `onDone` receives the final Status. Returns
	// Status::Ok when queued; on a handle that has already terminated, fires
	// `onDone` with ErrorCancelled and returns that status.
	Status appendRead(Function<void(BytesView)> &&reader, Function<void(Status)> &&onDone);
	Status appendWrite(BytesView data, Function<void(Status)> &&onDone);
};

// Handle representing a filesystem file-watch (see Looper/Queue::watchFile).
// The completion fires each time the watched name changes, with the observed
// WatchFlags in the completion `value`; it stays armed until the handle is
// cancelled. getPath() is the watched path as supplied; getLastEvent() is the
// WatchFlags most recently delivered.
class SPRT_API WatchHandle : public Handle {
public:
	virtual ~WatchHandle() = default;

	StringView getPath() const { return _path; }
	WatchFlags getMask() const { return _mask; }
	WatchFlags getLastEvent() const { return _last; }

protected:
	String _path;
	WatchFlags _mask = WatchFlags::None;
	WatchFlags _last = WatchFlags::None;
};

// Handle waiting for a 32-bit word to change (see Looper/Queue::waitOnAddress). The completion
// fires with the new value each time the word differs from getLastValue().
class SPRT_API AddressWaitHandle : public Handle {
public:
	virtual ~AddressWaitHandle() = default;

	uint32_t *getAddress() const { return _address; }
	uint32_t getLastValue() const { return _last; }

protected:
	uint32_t *_address = nullptr;
	uint32_t _last = 0;
};

// Handle representing a listening stream socket (see Looper/Queue::listenSocket).
// ListenInfo::onAccept runs on the looper thread once per accepted connection;
// the handle's completion fires once when the listener terminates. Cancel the
// handle to stop listening (an owned unix socket path is unlinked on teardown).
class SPRT_API ListenHandle : public Handle {
public:
	virtual ~ListenHandle() = default;

	// The address the socket is actually bound to: for TCP with port 0 the
	// resolved ephemeral port, otherwise the address as configured.
	const SocketAddress &getAddress() const;

	// The underlying socket descriptor (for diagnostics; owned by the handle).
	SocketHandle getSocket() const;
};

// All methods and callbacks belong to the socket's queue.
class SPRT_API DatagramHandle : public Handle {
public:
	const SocketAddress &getAddress() const;
	DatagramCapabilities getCapabilities() const;
	size_t getPendingPackets() const;
	size_t getPendingBytes() const;
	// Submission copies one complete packet. An accepted completion is deferred.
	Status send(BytesView, const DatagramDestination &, Function<void(Status)> && = {});
	// One outstanding notification. The thresholds are remaining queue capacity.
	Status whenWritable(size_t bytes, Function<void(Status)> &&);
};

// Handle representing one stream-socket connection - either accepted by a
// ListenHandle or created by Looper/Queue::connectSocket. All callbacks run on
// the looper thread. The handle finalizes once both directions are finished
// (peer EOF + local shutdownWrite, an error, or cancel()).
class SPRT_API StreamHandle : public Handle {
public:
	virtual ~StreamHandle() = default;

	// Start async reading: `reader` receives each incoming chunk; an empty
	// BytesView signals EOF (the peer closed its write side). Return anything
	// other than Status::Ok to stop further read delivery (the connection and
	// its write side stay usable). Only one reader is active at a time; calling
	// read() again replaces it.
	Status read(Function<Status(BytesView)> &&reader);

	// Reader for a stream created with `handles`: descriptors received with a
	// chunk are passed along with it and owned by the reader from then on.
	// Descriptors arriving while a plain reader is active are closed.
	Status read(Function<Status(BytesView, SpanView<NativeHandle>)> &&reader);

	// Copy `data` into the outgoing queue; it is flushed to the socket as
	// writability allows. Returns Ok when queued (or fully sent inline).
	Status write(BytesView data);

	// Queue `data` with descriptors attached to its first byte (non-empty data,
	// at most MaxPassedHandles). The descriptors are duplicated, the caller keeps
	// its own. Requires a stream created with `handles`.
	Status write(BytesView data, SpanView<NativeHandle> handles);

	Status setWriteWatermarks(size_t high, size_t low);
	size_t getPendingWriteBytes() const;
	SocketWriteResult writeSome(BytesView);
	Status whenWritable(Function<void(Status)> &&);
	// Synchronous accounting hook. Called after pending bytes change.
	// Keep the observer short. Dispatch follow-up I/O after it returns.
	void setWriteObserver(Function<void(size_t)> &&);
	Status pauseRead();
	Status resumeRead();

	static constexpr size_t MaxPassedHandles = 16;

	// Flush everything already queued, then shut down the write direction
	// (the peer observes EOF). Further write() calls fail.
	Status shutdownWrite();

	// Optional terminal notification, fired once with the final status when the
	// connection finishes (in addition to the Handle completion).
	void setCloseCallback(Function<void(Status)> &&);

	// The underlying socket descriptor (for diagnostics; owned by the handle).
	SocketAddress getPeerAddress() const;
	SocketHandle getSocket() const;
};

class SPRT_API ThreadHandle : public Handle, public PerformInterface {
public:
	virtual ~ThreadHandle();

	bool init(HandleClass *);

	// resume event processing for a nested run
	virtual void wakeup();

	// Perform Task's complete functions on this event queue
	virtual Status perform(Rc<Task> &&task) override { return Status::ErrorNotImplemented; }

	// Perform function on this event queue
	virtual Status perform(dispatch::Function<void()> &&func, Ref *target = nullptr,
			StringView tag = __SPRT_FUNC) override {
		return Status::ErrorNotImplemented;
	}

protected:
	uint32_t performAll(const Callback<void(uint32_t)> &unlockCallback);

	struct CallbackInfo {
		dispatch::Function<void()> fn;
		Rc<Ref> ref;
		StringView tag;
	};

	Rc<PoolRef> _pool;
	PerformEngine *_engine = nullptr;
	dispatch::Vector<Rc<Task>> _outputQueue;
	dispatch::Vector<CallbackInfo> _outputCallbacks;

	dispatch::Vector<Rc<Task>> _unsafeQueue;
	dispatch::Vector<CallbackInfo> _unsafeCallbacks;

	uint64_t _switchTimer = 0;
};

} // namespace sprt::dispatch

#endif /* RUNTIME_INCLUDE_SPRT_RUNTIME_DISPATCH_HANDLE_H_ */
