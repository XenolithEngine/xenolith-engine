/**
 Copyright (c) 2025 Stappler LLC <admin@stappler.dev>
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

#include <sprt/runtime/dispatch/looper.h>
#include <sprt/runtime/dispatch/bus.h>
#include <sprt/runtime/dispatch/thread_info.h>
#include <sprt/runtime/log.h>

namespace sprt::dispatch::platform {

Rc<QueueRef> getThreadQueue(QueueInfo &&);

}

namespace sprt::dispatch {

static thread_local Rc<Looper> tl_looper;

struct Looper::Data : public detail::AllocPool {
	ThreadPoolInfo threadPoolInfo;

	Rc<QueueRef> queue;
	Rc<ThreadHandle> threadHandle;
	Rc<ThreadPool> threadPool;
	const thread_info *threadInfo = nullptr;
	memory::pool_t *threadMemPool = nullptr;
	Thread::Id thisThreadId;
	bool suspendThreadsOnWakeup = false;

	dispatch::Set<Bus *> buses;
	sprt::mutex *mutex = nullptr;

	ThreadPool *getThreadPool() {
		if (!threadPool) {
			threadPool = Rc<ThreadPool>::create(ThreadPoolInfo(threadPoolInfo));
		}
		return threadPool;
	}

	static void cleanup(Data *d, Looper *l) {
		if (!d) {
			return;
		}

		// Looper cleanup can cause app finalization, so, prevent in with
		// initialize + terminate
		sprt::memory::pool::initialize();
		sprt::unique_lock lock(l->_mutex);

		// cleanup() is not guaranteed to run only once: it is invoked both directly
		// from ~Looper and from the threadMemPool cleanup that ~Looper kills, and a
		// late thread teardown (e.g. the file-epoll worker exiting via TLS
		// destructors after the queue was already released) can re-enter here with
		// queue already nulled (see the guarded use below). Guard the drain the same
		// way; otherwise this is a null deref -> SIGSEGV.
		if (d->queue) {
			d->queue->poll();
		}

		auto tmp = sprt::move(d->buses);
		d->buses.clear();
		d->buses.shrink_to_fit();

		for (auto &it : tmp) { it->invalidateLooper(l); }

		if (d->threadPool) {
			d->threadPool->cancel();
			d->threadPool = nullptr;
		}

		d->threadPoolInfo.ref = nullptr;

		d->queue->shutdown();

		if (d->threadHandle) {
			d->threadHandle->cancel();
			d->threadHandle = nullptr;
		}

		if (d->threadPool) {
			d->threadPool->cancel();
			d->threadPool = nullptr;
			oslog::vpdebug(__SPRT_LOCATION, "Looper", "Cleanup: ", thread_info::get()->name);
		}

		if (d->queue) {
			auto q = d->queue;
			d->queue = nullptr;
			q->cancel();
#if SPRT_REF_DEBUG
			if (q->getRef()->getReferenceCount() > 1) {
				auto tmp = q->getRef();
				q = nullptr;

				tmp->foreachBacktrace(
						[](uint64_t id, time_t t, const sprt::__pool_list<StringView> &vec) {
					dispatch::StringStream stream;
					stream << "[" << id << ":" << Time(t).toHttp<String>() << "]:\n";
					for (auto &it : vec) { stream << "\t" << it << "\n"; }
					oslog::vpdebug(__SPRT_LOCATION, "dispatch::Queue", stream.str());
				});
			} else {
				q = nullptr;
			}
#else
			q = nullptr;
#endif
		}
		lock.unlock();
		sprt::memory::pool::terminate();
	}

	void attachBus(Bus *bus) {
		sprt::unique_lock lock(*mutex);
		buses.emplace(bus);
	}

	void detachBus(Bus *bus) {
		sprt::unique_lock lock(*mutex);
		buses.erase(bus);
	}
};

Looper *Looper::acquire(LooperInfo &&info) {
	return acquire(move(info),
			QueueInfo{
				// SubmitImmediate activates SQPOLL for I/O heavy work, impractical for GUI and defaults
				// .flags = QueueFlags::SubmitImmediate | QueueFlags::ThreadNative,
				.flags = QueueFlags::ThreadNative,
				.engineMask = info.engineMask,
				.osIdleInterval = TimeInterval::milliseconds(100),
			});
}

Looper *Looper::acquire(LooperInfo &&info, QueueInfo &&qinfo) {
	if (tl_looper) {
		return tl_looper;
	}

	auto q = platform::getThreadQueue(move(qinfo));
	if (!q) {
		return nullptr;
	}

	tl_looper = Rc<Looper>::alloc(sprt::move(info), sprt::move(q));

	return tl_looper;
}

Looper *Looper::getIfExists() { return tl_looper; }

Status Looper::cleanup(Looper *l) {
	l->_active = false;
	Data::cleanup(l->_data, l);
	l->_data = nullptr;
	tl_looper = nullptr;
	return Status::Ok;
}

Looper::~Looper() {
	if (_data) {
		memory::pool::cleanup_kill(_data->threadMemPool, this,
				reinterpret_cast<memory::cleanup_fn>(cleanup));
		Data::cleanup(_data, this);
		_data = nullptr;
	}
}

Rc<TimerHandle> Looper::scheduleTimer(TimerInfo &&info, Ref *ref) {
	return _data->queue->scheduleTimer(move(info), ref);
}

Rc<Handle> Looper::schedule(TimeInterval timeout, dispatch::Function<void(Handle *, bool)> &&fn,
		Ref *ref) {
	return _data->queue->schedule(timeout, sprt::move(fn), ref);
}

Rc<PollHandle> Looper::listenPollableHandle(NativeHandle fd, PollFlags flags,
		CompletionHandle<PollHandle> &&cb, Ref *ref) {
	return _data->queue->listenPollableHandle(fd, flags, sprt::move(cb), ref);
}

Rc<PollHandle> Looper::listenPollableHandle(NativeHandle fd, PollFlags flags,
		dispatch::Function<Status(NativeHandle, PollFlags)> &&cb, Ref *ref) {
	return _data->queue->listenPollableHandle(fd, flags, sprt::move(cb), ref);
}

Rc<ProcessHandle> Looper::spawnProcess(ProcessInfo &&info, Ref *ref) {
	return _data->queue->spawnProcess(move(info), ref);
}

Rc<ProcessHandle> Looper::spawnProcess(StringView command, Function<void(StringView)> &&reader,
		Function<void(int exitCode, Status)> &&onExit, Ref *ref, ProcessFlags flags) {
	return _data->queue->spawnProcess(command, sprt::move(reader), sprt::move(onExit), ref, flags);
}

Rc<FileHandle> Looper::readFile(FileReadInfo &&info, Ref *ref) {
	return _data->queue->readFile(move(info), ref);
}

Rc<FileHandle> Looper::writeFile(FileWriteInfo &&info, Ref *ref) {
	return _data->queue->writeFile(move(info), ref);
}

Rc<FileHandle> Looper::readFile(StringView path, Function<void(BytesView)> &&reader,
		Function<void(Status)> &&onDone, Ref *ref) {
	return _data->queue->readFile(path, sprt::move(reader), sprt::move(onDone), ref);
}

Rc<FileHandle> Looper::writeFile(StringView path, BytesView data, OpenFlags flags,
		Function<void(Status)> &&onDone, Ref *ref) {
	return _data->queue->writeFile(path, data, flags, sprt::move(onDone), ref);
}

Rc<WatchHandle> Looper::watchFile(WatchInfo &&info, Ref *ref) {
	return _data->queue->watchFile(move(info), ref);
}

Rc<WatchHandle> Looper::watchFile(StringView path, WatchFlags mask,
		Function<Status(WatchFlags)> &&onChange, Ref *ref) {
	return _data->queue->watchFile(path, mask, sprt::move(onChange), ref);
}

Rc<AddressWaitHandle> Looper::waitOnAddress(AddressWaitInfo &&info, Ref *ref) {
	return _data->queue->waitOnAddress(move(info), ref);
}

Rc<AddressWaitHandle> Looper::waitOnAddress(uint32_t *address, uint32_t expected,
		Function<Status(uint32_t)> &&onChange, Ref *ref) {
	return _data->queue->waitOnAddress(address, expected, sprt::move(onChange), ref);
}

Rc<ListenHandle> Looper::listenSocket(ListenInfo &&info, Ref *ref) {
	return _data->queue->listenSocket(move(info), ref);
}

Rc<ListenHandle> Looper::listenSocket(const SocketAddress &addr,
		ListenInfo::AcceptCallback &&onAccept, Ref *ref) {
	return _data->queue->listenSocket(addr, sprt::move(onAccept), ref);
}

Rc<StreamHandle> Looper::adoptSocket(AcceptedSocket &&socket, Status *status) {
	if (getIfExists() != this) {
		AcceptedSocket rejected(sprt::move(socket));
		if (status) { *status = Status::ErrorNotPermitted; }
		return nullptr;
	}
	return _data->queue->adoptSocket(sprt::move(socket), status);
}

Rc<DatagramHandle> Looper::bindDatagram(DatagramInfo &&info, Ref *ref) {
	if (getIfExists() != this) {
		if (info.completion.fn) {
			info.completion.fn(info.completion.userdata, nullptr, 0, Status::ErrorNotPermitted);
		}
		return nullptr;
	}
	return _data->queue->bindDatagram(sprt::move(info), ref);
}

Rc<StreamHandle> Looper::connectSocket(ConnectInfo &&info, Ref *ref) {
	return _data->queue->connectSocket(move(info), ref);
}

Rc<StreamHandle> Looper::connectSocket(const SocketAddress &addr,
		Function<void(StreamHandle *, Status)> &&onConnect, Ref *ref) {
	return _data->queue->connectSocket(addr, sprt::move(onConnect), ref);
}

Status Looper::performOnThread(Rc<Task> &&task, bool immediate) {
	bool isOnThread = isOnThisThread();
	if (immediate && isOnThread) {
		task->run();
		return Status::Ok;
	}
	if (!isOnThread || _data->queue->performNext(move(task)) == Status::Declined) {
		return _data->threadHandle->perform(move(task));
	} else {
		return Status::Ok;
	}
}

Status Looper::performOnThread(dispatch::Function<void()> &&func, Ref *target, bool immediate,
		StringView tag) {
	bool isOnThread = isOnThisThread();
	if (immediate && isOnThread) {
		func();
		return Status::Ok;
	}
	if (!isOnThread
			|| _data->queue->performNext(sprt::move(func), target, tag) == Status::Declined) {
		return _data->threadHandle->perform(sprt::move(func), target, tag);
	} else {
		return Status::Ok;
	}
}

// Without workers the task goes to the looper's queue, never in place: the caller expects it to run
// later, and may hold what the task takes.
Status Looper::performAsync(Rc<Task> &&task, bool first) {
	if (_data->threadPoolInfo.threadCount == 0) {
		return performOnThread(sprt::move(task), false);
	}
	return _data->getThreadPool()->perform(sprt::move(task), first);
}

Status Looper::performAsync(dispatch::Function<void()> &&func, Ref *target, bool first,
		StringView tag) {
	if (_data->threadPoolInfo.threadCount == 0) {
		return performOnThread(sprt::move(func), target, false, tag);
	}
	return _data->getThreadPool()->perform(sprt::move(func), target, first, tag);
}

Status Looper::performHandle(Handle *h) { return _data->queue->runHandle(h); }

uint32_t Looper::poll() { return _data->queue->poll(); }

uint32_t Looper::wait(TimeInterval ival) { return _data->queue->wait(ival); }

Status Looper::run(TimeInterval ival, QueueWakeupInfo &&info) {
	_data->threadHandle->wakeup();

	auto ret = _data->queue->run(ival, move(info));

	if (_data->suspendThreadsOnWakeup) {
		_data->suspendThreadsOnWakeup = false;

		if (_data->threadPool) {
			_data->threadPool->cancel();
			_data->threadPool = nullptr;
		}
	}

	return ret;
}

Status Looper::wakeup(WakeupFlags flags) {
	if (hasFlag(flags, WakeupFlags::SuspendThreads)) {
		_data->suspendThreadsOnWakeup = true;
	}
	return _data->queue->wakeup(flags);
}

uint16_t Looper::getWorkersCount() const { return _data->threadPoolInfo.threadCount; }

memory::pool_t *Looper::getThreadMemPool() const { return _data->threadMemPool; }

const dispatch::Queue *Looper::getQueue() const { return _data->queue; }

ThreadPool *Looper::getThreadPool() const { return _data->getThreadPool(); }

bool Looper::isOnThisThread() const { return _data->thisThreadId == Thread::getCurrentThreadId(); }

Looper::Looper(LooperInfo &&info, Rc<QueueRef> &&q) {
	auto pool = q->getPool();
	memory::perform([&] {
		_data = new (pool) Data;
		_data->mutex = &_mutex;
		_data->queue = move(q);
		_data->threadHandle = _data->queue->addThreadHandle();
		_data->threadPoolInfo = ThreadPoolInfo{
			.flags = info.workersFlags,
			.name = info.name,
			.threadCount = info.workersCount,
			.complete = _data->threadHandle.get(),
			.ref = _data->threadHandle,
		};

		_data->threadPoolInfo.name =
				StringView(StreamTraits<char>::toString<String>(info.name, ":Worker")).pdup();

		thread_info::set(info.name);

		_data->threadInfo = thread_info::get();
		if (!_data->threadInfo || !_data->threadInfo->threadPool) {
			_data->threadMemPool = pool;
		} else {
			_data->threadMemPool = _data->threadInfo->threadPool;
			memory::pool::cleanup_register(_data->threadMemPool, this,
					reinterpret_cast<memory::cleanup_fn>(cleanup),
					memory::pool::cleanup_flags::cleanup_flags_plain);
		}

		_data->thisThreadId = Thread::getCurrentThreadId();
		_active = true;
	}, pool);
}

void Looper::attachBus(Bus *bus) {
	if (_data) {
		_data->attachBus(bus);
	}
}

void Looper::detachBus(Bus *bus) {
	if (_data) {
		_data->detachBus(bus);
	}
}

} // namespace sprt::dispatch
