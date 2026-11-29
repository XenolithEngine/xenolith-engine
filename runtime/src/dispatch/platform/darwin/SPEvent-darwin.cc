/**
 Copyright (c) 2025 Stappler Team <admin@stappler.org>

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

#include "SPEvent-darwin.h"
#include "SPEvent-kqueue.h"
#include "SPEvent-runloop.h"
#include "../fd/SPEventFile.h"
#include "../fd/SPEventStatWatch.h"
#include "../fd/SPEventSocket.h"

#include <signal.h>

namespace sprt::dispatch {

static int SignalsToIntercept[] = {SIGUSR1, SIGUSR2};

Queue::Data::Data(QueueRef *q, const QueueInfo &info) : QueueData(q, info.flags) {
	if (hasFlag(info.engineMask, QueueEngine::RunLoop)) {
		// init runloop classes

		auto runloop = new (memory::pool::acquire()) RunLoopData(_info.queue, this, info);
		if (runloop->_runLoop) {
			_submit = [](void *ptr) { return reinterpret_cast<RunLoopData *>(ptr)->submit(); };
			_poll = [](void *ptr) { return reinterpret_cast<RunLoopData *>(ptr)->poll(); };
			_wait = [](void *ptr, TimeInterval ival) {
				return reinterpret_cast<RunLoopData *>(ptr)->wait(ival);
			};
			_run = [](void *ptr, TimeInterval ival, QueueWakeupInfo &&info) {
				return reinterpret_cast<RunLoopData *>(ptr)->run(ival, info.flags, info.timeout);
			};
			_wakeup = [](void *ptr, WakeupFlags flags) {
				return reinterpret_cast<RunLoopData *>(ptr)->wakeup(flags);
			};
			_cancel = [](void *ptr) { reinterpret_cast<RunLoopData *>(ptr)->cancel(); };
			_destroy = [](void *ptr) { delete reinterpret_cast<RunLoopData *>(ptr); };

			_timer = [](QueueData *d, void *ptr, TimerInfo &&info) -> Rc<TimerHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return Rc<RunLoopTimerHandle>::create(&data->_runloopTimerClass, move(info));
			};

			_thread = [](QueueData *d, void *ptr) -> Rc<ThreadHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return Rc<RunLoopThreadHandle>::create(&data->_runloopThreadClass);
			};

			// Keep the portable TCP probe for Apple targets without the native bridge.
			// The macOS readiness source below replaces this hook when it initializes.
			_socketPoll = [](QueueData *d, void *ptr, SocketHandle sock, PollFlags flags,
									 CompletionHandle<PollHandle> &&cb) -> Rc<PollHandle> {
				return makeSocketProbeHandle(d, sock, flags, sprt::move(cb));
			};
			_spawnProcess = [](QueueData *d, void *ptr, ProcessInfo &&info,
									Ref *ref) -> Rc<ProcessHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return spawnProcessRunLoop(d, &data->_runloopProcessClass, sprt::move(info), ref);
			};

			_makeFileHandle = [](QueueData *d, void *ptr, Rc<FileState> &&state) -> Rc<FileHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return makeFileInlineHandle(d, &data->_runloopFileClass, sprt::move(state));
			};

			// No filesystem-notification primitive either (FSEvents is outside the
			// freestanding CF surface), so file-watch uses the portable stat-polling
			// watch driven by a repeating reactor timer.
			_watchFile = [](QueueData *d, void *ptr, WatchInfo &&info,
								 Ref *ref) -> Rc<WatchHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return makeStatWatchHandle(d, &data->_runloopWatchClass, sprt::move(info), ref);
			};

			setupRunLoopHandleClass<RunLoopTimerHandle, RunLoopTimerSource>(&_info,
					&_runloopTimerClass, true);
			setupRunLoopHandleClass<RunLoopThreadHandle, RunLoopThreadSource>(&_info,
					&_runloopThreadClass, true);
			setupRunLoopProcessHandleClass(&_info, &_runloopProcessClass);
			setupInlineFileHandleClass(&_info, &_runloopFileClass);
			setupStatWatchClass(&_info, &_runloopWatchClass);
			setupSocketHandleClasses(&_info, this);
			setupSocketProbeClass(&_info, &_socketProbeClass);
#if SPRT_MACOS
			if (runloop->initSocketBridge()) {
				setupRunLoopHandleClass<RunLoopSocketHandle, RunLoopSocketSource>(
						&_info, &_runloopSocketClass, true);
				_nativeRunLoopSocketPoll = true;
				_listenHandle = [](QueueData *d, void *, NativeHandle handle, PollFlags flags,
											CompletionHandle<PollHandle> &&cb) -> Rc<PollHandle> {
					auto data = static_cast<Queue::Data *>(d);
					return Rc<RunLoopSocketHandle>::create(&data->_runloopSocketClass,
							handle.fd, flags, sprt::move(cb));
				};
				_socketPoll = [](QueueData *d, void *, SocketHandle sock, PollFlags flags,
										 CompletionHandle<PollHandle> &&cb) -> Rc<PollHandle> {
					auto data = static_cast<Queue::Data *>(d);
					return Rc<RunLoopSocketHandle>::create(&data->_runloopSocketClass,
							int(sock), flags, sprt::move(cb));
				};
			}
#endif

			_platformQueue = runloop;
			_engine = QueueEngine::RunLoop;
			return;
		} else {
			runloop->~RunLoopData();
		}
	}

	if (hasFlag(info.engineMask, QueueEngine::KQueue)) {
		// init kqueue classes

		auto queue = new (memory::pool::acquire())
				KQueueData(_info.queue, this, info, SignalsToIntercept);
		if (queue->_kqueueFd >= 0) {
			_submit = [](void *ptr) { return reinterpret_cast<KQueueData *>(ptr)->submit(); };
			_poll = [](void *ptr) { return reinterpret_cast<KQueueData *>(ptr)->poll(); };
			_wait = [](void *ptr, TimeInterval ival) {
				return reinterpret_cast<KQueueData *>(ptr)->wait(ival);
			};
			_run = [](void *ptr, TimeInterval ival, QueueWakeupInfo &&info) {
				return reinterpret_cast<KQueueData *>(ptr)->run(ival, info.flags, info.timeout);
			};
			_wakeup = [](void *ptr, WakeupFlags flags) {
				return reinterpret_cast<KQueueData *>(ptr)->wakeup(flags);
			};
			_cancel = [](void *ptr) { reinterpret_cast<KQueueData *>(ptr)->cancel(); };
			_destroy = [](void *ptr) { delete reinterpret_cast<KQueueData *>(ptr); };

			_timer = [](QueueData *d, void *ptr, TimerInfo &&info) -> Rc<TimerHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return Rc<KQueueTimerHandle>::create(&data->_kqueueTimerClass, move(info));
			};

			_thread = [](QueueData *d, void *ptr) -> Rc<ThreadHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return Rc<KQueueThreadHandle>::create(&data->_kqueueThreadClass);
			};

			_listenHandle = [](QueueData *d, void *ptr, NativeHandle handle, PollFlags flags,
									CompletionHandle<PollHandle> &&cb) -> Rc<PollHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return Rc<ReadKQueueHandle>::create(&data->_kqueuePollFdClass, handle.fd, flags,
						sprt::move(cb));
			};

			_socketPoll = [](QueueData *d, void *ptr, SocketHandle sock, PollFlags flags,
									 CompletionHandle<PollHandle> &&cb) -> Rc<PollHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return Rc<ReadKQueueHandle>::create(&data->_kqueuePollFdClass, int(sock), flags,
						sprt::move(cb));
			};

			_spawnProcess = [](QueueData *d, void *ptr, ProcessInfo &&info,
									Ref *ref) -> Rc<ProcessHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return spawnProcessKQueue(d, &data->_kqueueProcessClass, sprt::move(info), ref);
			};

			// kqueue cannot poll regular files, so file I/O uses the portable
			// inline (timer-driven) strategy.
			_makeFileHandle = [](QueueData *d, void *ptr, Rc<FileState> &&state) -> Rc<FileHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				return makeFileInlineHandle(d, &data->_kqueueFileClass, sprt::move(state));
			};

			_watchFile = [](QueueData *d, void *ptr, WatchInfo &&info,
								 Ref *ref) -> Rc<WatchHandle> {
				auto data = reinterpret_cast<Queue::Data *>(d);
				auto h = Rc<KQueueWatchHandle>::create(&data->_kqueueWatchClass, info.path,
						info.mask, sprt::move(info.completion));
				if (h && ref) {
					h->setUserdata(ref);
				}
				return h;
			};

			setupKQueueHandleClass<KQueueTimerHandle, KQueueTimerSource>(&_info, &_kqueueTimerClass,
					true);
			setupKQueueHandleClass<KQueueThreadHandle, KQueueThreadSource>(&_info,
					&_kqueueThreadClass, true);
			setupKQueueHandleClass<ReadKQueueHandle, ReadKQueueSource>(&_info, &_kqueuePollFdClass,
					true);
			setupKQueueHandleClass<ProcessKQueueHandle, ProcessKQueueSource>(&_info,
					&_kqueueProcessClass, true);
			_kqueueProcessClass.cancelFn = ProcessKQueueHandle::cancelClass;
			setupKQueueHandleClass<KQueueWatchHandle, KQueueWatchSource>(&_info, &_kqueueWatchClass,
					true);
			setupInlineFileHandleClass(&_info, &_kqueueFileClass);
			setupSocketHandleClasses(&_info, this);

			_platformQueue = queue;
			_engine = QueueEngine::KQueue;
			return;
		} else {
			queue->~KQueueData();
		}
	}
}

} // namespace sprt::dispatch

namespace sprt::dispatch::platform {

Rc<QueueRef> getThreadQueue(QueueInfo &&info) {
	// Allow only CFRunLoop

	info.engineMask &= QueueEngine::RunLoop | QueueEngine::KQueue;

	return Queue::create(move(info));
}

} // namespace sprt::dispatch::platform
