/**
 Copyright (c) 2025 Stappler LLC <admin@stappler.dev>
 Copyright (c) 2025 Stappler Team <admin@stappler.org>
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

#ifndef RUNTIME_INCLUDE_SPRT_RUNTIME_DISPATCH_LOOPER_H_
#define RUNTIME_INCLUDE_SPRT_RUNTIME_DISPATCH_LOOPER_H_

#include <sprt/runtime/dispatch/queue.h>

namespace sprt::dispatch {

class Bus;

struct SPRT_API LooperInfo {
	StringView name = StringView("Main");
	uint16_t workersCount =
			uint16_t(sprt::thread::hardware_concurrency()); // 0 if no workers required
	ThreadPoolFlags workersFlags = ThreadPoolFlags::LazyInit;
	QueueEngine engineMask = QueueEngine::Any;
};

/* Looper - common event processing primitive,
 * that uses OS-dependent implementation for threaded tasks and timers
 *
 * Only one Looper per thread is allowed
 */
class SPRT_API Looper final : public Ref {
public:
	// acquire looper for a current thread
	// LooperInfo will be assigned to Looper only on first call
	static Looper *acquire(LooperInfo && = LooperInfo());

	static Looper *acquire(LooperInfo &&, QueueInfo &&);

	static Looper *getIfExists();

	virtual ~Looper();

	Rc<TimerHandle> scheduleTimer(TimerInfo &&, Ref * = nullptr);

	// Schedule function on timeout
	// Please, do not try to reset this timer, just schedule another one
	Rc<Handle> schedule(TimeInterval, Function<void(Handle *, bool success)> &&, Ref * = nullptr);

	// Value in completion is PollFlags
	// Uses Handle userdata slot for the Ref
	Rc<PollHandle> listenPollableHandle(NativeHandle, PollFlags, CompletionHandle<PollHandle> &&,
			Ref * = nullptr);

	// Uses Handle userdata slot for a private data
	Rc<PollHandle> listenPollableHandle(NativeHandle, PollFlags,
			Function<Status(NativeHandle, PollFlags)> &&, Ref * = nullptr);

	// Spawn a child process running `command` via the system shell. The returned
	// handle represents the process; its completion fires once on exit with the
	// exit code in `value`. ProcessInfo::reader receives merged stdout/stderr.
	Rc<ProcessHandle> spawnProcess(ProcessInfo &&, Ref * = nullptr);

	// Convenience form: `reader` receives output chunks; `onExit` receives the
	// exit code and final Status.
	Rc<ProcessHandle> spawnProcess(StringView command, Function<void(StringView)> &&reader,
			Function<void(int exitCode, Status)> &&onExit, Ref * = nullptr,
			ProcessFlags = ProcessFlags::None);

	// Asynchronous file I/O on this loop (non-blocking, no worker threads).
	// readFile streams the file's bytes to the reader (each chunk on this thread)
	// and fires the completion once when done; writeFile writes the given bytes
	// honoring OpenFlags::Append and OpenFlags::CreateExclusive. The returned
	// FileHandle can be reused to append further sequential operations via
	// FileHandle::appendRead / appendWrite.
	Rc<FileHandle> readFile(FileReadInfo &&, Ref * = nullptr);
	Rc<FileHandle> writeFile(FileWriteInfo &&, Ref * = nullptr);

	// Convenience forms (path + plain callbacks).
	Rc<FileHandle> readFile(StringView path, Function<void(BytesView)> &&reader,
			Function<void(Status)> &&onDone, Ref * = nullptr);
	Rc<FileHandle> writeFile(StringView path, BytesView data, OpenFlags,
			Function<void(Status)> &&onDone, Ref * = nullptr);

	// Watch a single file by name for filesystem changes. The completion fires on
	// each change with the observed WatchFlags in `value` and stays armed until
	// the handle is cancelled. On Linux/Android this is inotify-backed and robust
	// to atomic-replace saves; returns nullptr where no backend implementation
	// exists (currently non-Linux/Android).
	Rc<WatchHandle> watchFile(WatchInfo &&, Ref * = nullptr);

	// Convenience form: `onChange` receives the WatchFlags of each change; return
	// anything other than Status::Ok to cancel the watch.
	Rc<WatchHandle> watchFile(StringView path, WatchFlags,
			Function<Status(WatchFlags)> &&onChange, Ref * = nullptr);

	// Wait for a 32-bit word to change, possibly in memory shared with another
	// process (see AddressWaitInfo). Returns nullptr where the backend has no
	// implementation.
	Rc<AddressWaitHandle> waitOnAddress(AddressWaitInfo &&, Ref * = nullptr);

	// Convenience form: `onChange` receives the new value; return anything other
	// than Status::Ok to cancel the wait.
	Rc<AddressWaitHandle> waitOnAddress(uint32_t *address, uint32_t expected,
			Function<Status(uint32_t)> &&onChange, Ref * = nullptr);

	// Listen for stream-socket connections on ListenInfo::address (see
	// SocketAddress for the accepted text forms): onAccept runs on this thread
	// once per connection, the completion fires once when the listener
	// terminates. Returns nullptr where the backend has no socket support
	// (wasm, CFRunLoop) or when bind/listen fails.
	Rc<ListenHandle> listenSocket(ListenInfo &&, Ref * = nullptr);
	Rc<ListenHandle> listenSocket(const SocketAddress &, ListenInfo::AcceptCallback &&onAccept,
			Ref * = nullptr);

	// Open a stream-socket connection (non-blocking); the completion fires
	// exactly once with the connect result (possibly synchronously). Reads and
	// writes may be issued on the returned handle right away.
	Rc<StreamHandle> adoptSocket(AcceptedSocket &&, Status * = nullptr);
	Rc<DatagramHandle> bindDatagram(DatagramInfo &&, Ref * = nullptr);

	Rc<StreamHandle> connectSocket(ConnectInfo &&, Ref * = nullptr);
	Rc<StreamHandle> connectSocket(const SocketAddress &,
			Function<void(StreamHandle *, Status)> &&onConnect, Ref * = nullptr);

	// Perform task on this thread (only Complete callback will be executed)
	// If current thread is looper thread - performs in place
	Status performOnThread(Rc<Task> &&task, bool immediate = false);

	// Perform function on this thread
	// If current thread is looper thread - performs in place
	Status performOnThread(Function<void()> &&func, Ref *target, bool immediate = false,
			StringView tag = __SPRT_FUNC);

	// Perform task in workers pool (if there is one)
	Status performAsync(Rc<Task> &&task, bool first = false);

	// Perform function in workers pool (if there is one)
	Status performAsync(Function<void()> &&, Ref * = nullptr, bool first = false,
			StringView tag = __SPRT_FUNC);

	// Perform Handle in queue (if supported)
	Status performHandle(Handle *);

	// non-blocking poll
	uint32_t poll();

	// wait until next event, or timeout
	uint32_t wait(TimeInterval = TimeInterval());

	// Run for some time or infinite
	// QueueWakeupFlags can be defined for a wakeup on timer
	//
	// Done when timeout expired
	// Ok on graceful wakeup
	// Suspended on forced wakeup
	// ErrorCancelled when graceful wakeup failed on timeout
	//
	// You can set QueueWakeupInfo for timeout wakeup mode
	Status run(TimeInterval = TimeInterval::Infinite, QueueWakeupInfo && = QueueWakeupInfo());

	// wakeup looper from `run`
	// returns ErrorNotImplemented if requested parameters is not supported
	Status wakeup(WakeupFlags = WakeupFlags::ContextDefault);

	uint16_t getWorkersCount() const;

	memory::pool_t *getThreadMemPool() const;

	const Queue *getQueue() const;

	ThreadPool *getThreadPool() const;

	bool isOnThisThread() const;

	void attachBus(Bus *);
	void detachBus(Bus *);

protected:
	struct Data;

	static Status cleanup(Looper *);

	template <typename _Tp, typename... _Args>
	friend constexpr _Tp *sprt::__construct_at(_Tp *__location, _Args &&...__args) noexcept;

	Looper(LooperInfo &&, Rc<QueueRef> &&);

	sprt::mutex _mutex;
	sprt::atomic<bool> _active;
	Data *_data = nullptr;
};

} // namespace sprt::dispatch

#endif /* RUNTIME_INCLUDE_SPRT_RUNTIME_DISPATCH_LOOPER_H_ */
