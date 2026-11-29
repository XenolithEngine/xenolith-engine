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

#include <sprt/runtime/dispatch/handle.h>
#include <sprt/runtime/dispatch/queue.h>
#include <sprt/runtime/log.h>

namespace sprt::dispatch {

Rc<SharedRef<Queue>> Queue::create(QueueInfo &&info) {
	return Rc<QueueRef>::create(SharedRefMode::Allocator, move(info));
}

Queue::~Queue() {
	if (_data) {
		sprt::destroy_at(_data);
		_data = nullptr;
	}
}

bool Queue::init(const QueueInfo &info) {
	memory::perform([&] { _data = new (getPool()) Data(static_cast<QueueRef *>(getRef()), info); },
			getPool());
	return _data != nullptr && _data->isValid();
}

Rc<TimerHandle> Queue::scheduleTimer(TimerInfo &&info, Ref *ref) {
	if (info.count == 0 || (!info.interval && !info.timeout)) {
		oslog::vperror(__SPRT_LOCATION, "dispatch::Queue", "Invalid parameters for timer");
		return nullptr;
	}

	auto h = _data->scheduleTimer(move(info));
	h->setUserdata(ref);
	_data->runHandle(h);
	return h;
}

Rc<Handle> Queue::schedule(TimeInterval timeout, dispatch::Function<void(Handle *, bool)> &&fn,
		Ref *ref) {
	struct ScheduleData : Ref {
		dispatch::Function<void(Handle *, bool)> fn;
		Rc<Ref> ref;
	};

	auto data = Rc<ScheduleData>::alloc();
	data->fn = sprt::move(fn);
	data->ref = ref;

	return scheduleTimer(
			TimerInfo{
				.completion = TimerInfo::Completion::create<ScheduleData>(data,
						[](ScheduleData *data, TimerHandle *handle, uint32_t value, Status status) {
		if (data->fn) {
			if (status == Status::Done) {
				data->fn(handle, true);
			} else if (!isSuccessful(status)) {
				data->fn(handle, false);
			}
		}
	}),
				.timeout = timeout,
				.interval = TimeInterval(),
				.count = 1,
			},
			data);
}

Rc<PollHandle> Queue::listenPollableHandle(NativeHandle handle, PollFlags flags,
		CompletionHandle<PollHandle> &&cb, Ref *ref) {
	Rc<PollHandle> h = _data->listenHandle(handle, flags, move(cb));
	if (h) {
		h->setUserdata(ref);
		_data->runHandle(h);
	}
	return h;
}

// Uses Handle userdata slot for a private data
Rc<PollHandle> Queue::listenPollableHandle(NativeHandle handle, PollFlags flags,
		dispatch::Function<Status(NativeHandle fd, PollFlags)> &&cb, Ref *ref) {
	struct PollData : public Ref {
		NativeHandle handle = NativeHandle(nullptr);
		dispatch::Function<Status(NativeHandle fd, PollFlags)> cb;
		Rc<Ref> ref;
	};

	auto data = Rc<PollData>::alloc();
	data->handle = handle;
	data->cb = sprt::move(cb);
	data->ref = ref;

	auto h = listenPollableHandle(handle, flags,
			CompletionHandle<PollHandle>::create<PollData>(data,
					[](PollData *data, PollHandle *handle, uint32_t value, Status st) {
		if (st == Status::Ok) {
			if (data->cb(data->handle, PollFlags(value)) != Status::Ok) {
				handle->cancel();
			}
		}
	}));
	if (h) {
		h->setUserdata(data);
	}
	return h;
}

Rc<ProcessHandle> Queue::spawnProcess(ProcessInfo &&info, Ref *ref) {
	auto h = _data->spawnProcess(move(info), ref);
	if (h) {
		_data->runHandle(h);
	}
	return h;
}

Rc<ProcessHandle> Queue::spawnProcess(StringView command,
		dispatch::Function<void(StringView)> &&reader,
		dispatch::Function<void(int exitCode, Status)> &&onExit, Ref *ref, ProcessFlags flags) {
	struct ProcessCbData : public Ref {
		dispatch::Function<void(StringView)> reader;
		dispatch::Function<void(int, Status)> onExit;
		Rc<Ref> ref;
	};

	auto data = Rc<ProcessCbData>::alloc();
	data->reader = sprt::move(reader);
	data->onExit = sprt::move(onExit);
	data->ref = ref;

	ProcessInfo info;
	info.command = command;
	info.flags = flags;
	if (data->reader) {
		info.reader = [data](StringView bytes) { data->reader(bytes); };
	}
	info.completion = ProcessInfo::Completion::create<ProcessCbData>(data,
			[](ProcessCbData *data, ProcessHandle *handle, uint32_t value, Status st) {
		if (data->onExit) {
			data->onExit(int(value), st);
		}
	});

	return spawnProcess(move(info), data);
}

Rc<FileHandle> Queue::readFile(FileReadInfo &&info, Ref *ref) {
	auto h = _data->readFile(move(info), ref);
	if (h) {
		_data->runHandle(h);
	}
	return h;
}

Rc<FileHandle> Queue::writeFile(FileWriteInfo &&info, Ref *ref) {
	auto h = _data->writeFile(move(info), ref);
	if (h) {
		_data->runHandle(h);
	}
	return h;
}

Rc<FileHandle> Queue::readFile(StringView path, dispatch::Function<void(BytesView)> &&reader,
		dispatch::Function<void(Status)> &&onDone, Ref *ref) {
	struct FileCbData : public Ref {
		dispatch::Function<void(BytesView)> reader;
		dispatch::Function<void(Status)> onDone;
		Rc<Ref> ref;
	};

	auto data = Rc<FileCbData>::alloc();
	data->reader = sprt::move(reader);
	data->onDone = sprt::move(onDone);
	data->ref = ref;

	FileReadInfo info;
	info.path = path;
	if (data->reader) {
		info.reader = [data](BytesView bytes) { data->reader(bytes); };
	}
	info.completion = FileReadInfo::Completion::create<FileCbData>(data,
			[](FileCbData *data, FileHandle *handle, uint32_t value, Status st) {
		if (data->onDone) {
			data->onDone(st);
		}
	});

	return readFile(move(info), data);
}

Rc<FileHandle> Queue::writeFile(StringView path, BytesView wdata, OpenFlags flags,
		dispatch::Function<void(Status)> &&onDone, Ref *ref) {
	struct FileCbData : public Ref {
		dispatch::Function<void(Status)> onDone;
		Rc<Ref> ref;
	};

	auto data = Rc<FileCbData>::alloc();
	data->onDone = sprt::move(onDone);
	data->ref = ref;

	FileWriteInfo info;
	info.path = path;
	info.data = wdata;
	info.flags = flags;
	info.completion = FileWriteInfo::Completion::create<FileCbData>(data,
			[](FileCbData *data, FileHandle *handle, uint32_t value, Status st) {
		if (data->onDone) {
			data->onDone(st);
		}
	});

	return writeFile(move(info), data);
}

Rc<WatchHandle> Queue::watchFile(WatchInfo &&info, Ref *ref) {
	auto h = _data->watchFile(move(info), ref);
	if (h) {
		_data->runHandle(h);
	}
	return h;
}

Rc<WatchHandle> Queue::watchFile(StringView path, WatchFlags mask,
		dispatch::Function<Status(WatchFlags)> &&onChange, Ref *ref) {
	struct WatchCbData : public Ref {
		dispatch::Function<Status(WatchFlags)> cb;
		Rc<Ref> ref;
	};

	auto data = Rc<WatchCbData>::alloc();
	data->cb = sprt::move(onChange);
	data->ref = ref;

	WatchInfo info;
	info.path = path;
	info.mask = mask;
	info.completion = WatchInfo::Completion::create<WatchCbData>(data,
			[](WatchCbData *data, WatchHandle *handle, uint32_t value, Status st) {
		if (st == Status::Ok) {
			if (data->cb && data->cb(WatchFlags(value)) != Status::Ok) {
				handle->cancel();
			}
		}
	});

	return watchFile(move(info), data);
}

Rc<AddressWaitHandle> Queue::waitOnAddress(AddressWaitInfo &&info, Ref *ref) {
	auto h = _data->waitOnAddress(move(info), ref);
	if (h) {
		_data->runHandle(h);
	}
	return h;
}

Rc<AddressWaitHandle> Queue::waitOnAddress(uint32_t *address, uint32_t expected,
		dispatch::Function<Status(uint32_t)> &&onChange, Ref *ref) {
	struct AddressWaitCbData : public Ref {
		dispatch::Function<Status(uint32_t)> cb;
		Rc<Ref> ref;
	};

	auto data = Rc<AddressWaitCbData>::alloc();
	data->cb = sprt::move(onChange);
	data->ref = ref;

	AddressWaitInfo info;
	info.address = address;
	info.expected = expected;
	info.completion = AddressWaitInfo::Completion::create<AddressWaitCbData>(data,
			[](AddressWaitCbData *data, AddressWaitHandle *handle, uint32_t value, Status st) {
		if (st == Status::Ok) {
			if (data->cb && data->cb(value) != Status::Ok) {
				handle->cancel();
			}
		}
	});

	return waitOnAddress(move(info), data);
}

Rc<ListenHandle> Queue::listenSocket(ListenInfo &&info, Ref *ref) {
	auto h = _data->listenSocket(move(info), ref);
	if (h) {
		_data->runHandle(h);
	}
	return h;
}

Rc<ListenHandle> Queue::listenSocket(const SocketAddress &addr,
		ListenInfo::AcceptCallback &&onAccept, Ref *ref) {
	ListenInfo info;
	info.address = addr;
	info.onAccept = sprt::move(onAccept);
	return listenSocket(move(info), ref);
}

Rc<StreamHandle> Queue::connectSocket(ConnectInfo &&info, Ref *ref) {
	auto h = _data->connectSocket(move(info), ref);
	if (h) {
		_data->runHandle(h);
	}
	return h;
}

Rc<StreamHandle> Queue::connectSocket(const SocketAddress &addr,
		dispatch::Function<void(StreamHandle *, Status)> &&onConnect, Ref *ref) {
	struct ConnectCbData : public Ref {
		dispatch::Function<void(StreamHandle *, Status)> cb;
		Rc<Ref> ref;
	};

	auto data = Rc<ConnectCbData>::alloc();
	data->cb = sprt::move(onConnect);
	data->ref = ref;

	ConnectInfo info;
	info.address = addr;
	info.completion = ConnectInfo::Completion::create<ConnectCbData>(data,
			[](ConnectCbData *data, StreamHandle *handle, uint32_t value, Status st) {
		if (data->cb) {
			data->cb(handle, st);
		}
	});

	return connectSocket(move(info), data);
}

Rc<ThreadHandle> Queue::addThreadHandle() {
	auto h = _data->addThreadHandle();
	_data->runHandle(h);
	return h;
}

Status Queue::runHandle(Handle *h) {
	if (h->getStatus() != Status::Declined) {
		return Status::ErrorAlreadyPerformed;
	}

	return _data->runHandle(h);
}

Status Queue::submitPending() {
	_data->resumeAll();
	return _data->submit();
}

// non-blocking poll
uint32_t Queue::poll() {
	return memory::perform([&] {
		_data->resumeAll();
		_data->submit();
		return _data->poll();
	}, getPool());
}

// wait until next event or timeout
uint32_t Queue::wait(TimeInterval ival) {
	return memory::perform([&] {
		_data->resumeAll();
		_data->submit();
		return _data->wait(ival);
	}, getPool());
}

// run for some time
Status Queue::run(TimeInterval ival, QueueWakeupInfo &&info) {
	return memory::perform([&] {
		_data->resumeAll();
		_data->submit();
		return _data->run(ival, move(info));
	}, getPool());
}

Status Queue::wakeup(WakeupFlags flags) { return _data->wakeup(flags); }

void Queue::cancel() {
	_data->cancel();
	delete _data;
	_data = nullptr;
}

void Queue::shutdown() { _data->shutdown(); }

QueueFlags Queue::getFlags() const { return _data->_flags; }

QueueEngine Queue::getEngine() const { return _data->_engine; }
bool Queue::supportsNativeSocketReadiness() const {
	const auto engine = _data->_engine;
	return engine == QueueEngine::EPoll || engine == QueueEngine::URing
			|| engine == QueueEngine::KQueue || _data->_nativeRunLoopSocketPoll;
}

NativeHandle Queue::getHandle() const { return _data->_handle; }

Status Queue::performNext(Rc<Task> &&task) { return _data->perform(move(task)); }

Status Queue::performNext(dispatch::Function<void()> &&fn, Ref *ref, StringView tag) {
	return _data->perform(sprt::move(fn), ref, tag);
}

} // namespace sprt::dispatch
