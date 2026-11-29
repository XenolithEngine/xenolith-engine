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

#include "SPEvent-runloop.h"
#include "SPEvent-darwin.h"
#include "../fd/SPEventProcess.h"

#include <unistd.h>
#if SPRT_MACOS
#include <sys/event.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <errno.h>
#include <sprt/cxx/map>
#endif

// macOS provides waitpid() in libSystem, but the runtime's freestanding include path does not expose
// <sys/wait.h>; declare the prototype directly (the exit code is decoded via decodeWaitStatus()). The
// option value 1 is WNOHANG (stable across the BSD/macOS ABI) — poll the child without blocking.
extern "C" int waitpid(int __pid, int *__status, int __options);

namespace sprt::dispatch {

static constexpr int RunLoopWaitNoHang = 1; // WNOHANG

static void RunLoopData_terminate(_CFRunLoopTimerRef timer, void *ptr) {
	auto ctx = reinterpret_cast<RunLoopData::RunContext *>(ptr);
	ctx->queue->stopContext(ctx, ctx->runWakeupFlags, false);
}

static const void *RunLoopData_retainTimer(const void *ptr) {
	sprt::retain(((RunLoopTimerHandle *)ptr));
	return ptr;
}

static void RunLoopData_releaseTimer(const void *ptr) {
	sprt::release(((RunLoopTimerHandle *)ptr), 0);
}

static void RunLoopData_performTimer(_CFRunLoopTimerRef timer, void *ptr) {
	auto handle = (RunLoopTimerHandle *)ptr;
	auto d = handle->getClass()->info->data;
	auto l = (RunLoopData *)d->_platformQueue;

	NotifyData data;
	data.result = 1;
	data.queueFlags = 0;
	data.userFlags = 0;

	d->notify(handle, data);

	if (l->_runContext) {
		++l->_runContext->nevents;
	}
}

void RunLoopData::addTimer(RunLoopTimerHandle *handle, RunLoopTimerSource *source) {
	auto init = _CFAbsoluteTimeGetCurrent() + source->timeout.toDoubleSeconds();
	auto interval = source->interval.toDoubleSeconds();

	// set timer then run
	_CFRunLoopTimerContext context{
		.version = 0,
		.info = handle,
		.retain = &RunLoopData_retainTimer,
		.release = &RunLoopData_releaseTimer,
		.copyDescription = nullptr,
	};

	source->timer = _CFRunLoopTimerCreate(_kCFAllocatorDefault, init, interval, 0, 0,
			&RunLoopData_performTimer, &context);

	_CFRunLoopAddTimer(_runLoop, source->timer, _kCFRunLoopCommonModes);
}

void RunLoopData::removeTimer(RunLoopTimerHandle *handle, RunLoopTimerSource *source) {
	if (source->timer) {
		_CFRunLoopRemoveTimer(_runLoop, source->timer, _kCFRunLoopCommonModes);
		_CFRelease(source->timer);
		source->timer = nullptr;
	}
}

void RunLoopData::trigger(Handle *handle, NotifyData notifyData) {
	auto hRefId = sprt::retain(handle); // protect handle from removal
	auto qRefId = sprt::retain(_queue); // protect self from removal
	_CFRunLoopPerformBlock(_runLoop, _kCFRunLoopCommonModes, ^{
	  if (_runContext) {
		  ++_runContext->nevents;
	  }
	  _data->notify(handle, notifyData);
	  sprt::release(handle, hRefId);
	  sprt::release(_queue, qRefId);
	});
	_CFRunLoopWakeUp(_runLoop);
}

uint32_t RunLoopData::enter(RunContext *ctx, TimeInterval ival) {
	pushContext(ctx, ctx->mode);

	if (!ival) {
		auto result = _CFRunLoopRunInMode(_kCFRunLoopDefaultMode, 0, true);
		while (ctx->state == RunContext::Running && result == _kCFRunLoopRunHandledSource) {
			result = _CFRunLoopRunInMode(_kCFRunLoopDefaultMode, 0, true);
		}
	} else {
		_CFRunLoopRun();
	}

	popContext(ctx);

	return ctx->nevents;
}

Status RunLoopData::submit() { return Status::Ok; }

uint32_t RunLoopData::poll() {
	RunContext ctx;
	ctx.mode = RunContext::Poll;

	return enter(&ctx, TimeInterval());
}

uint32_t RunLoopData::wait(TimeInterval ival) {
	RunContext ctx;
	ctx.mode = RunContext::Wait;

	// set timer then run
	_CFRunLoopTimerContext context{
		.version = 0,
		.info = &ctx,
		.retain = nullptr,
		.release = nullptr,
		.copyDescription = nullptr,
	};

	_CFRunLoopTimerRef timer = nullptr;
	if (ival && ival != TimeInterval::Infinite) {
		timer = _CFRunLoopTimerCreate(_kCFAllocatorDefault,
				_CFAbsoluteTimeGetCurrent() + ival.toDoubleSeconds(), 0, 0, 0,
				&RunLoopData_terminate, &context);
		_CFRunLoopAddTimer(_runLoop, timer, _kCFRunLoopCommonModes);
	}

	auto ret = enter(&ctx, ival);

	if (timer) {
		_CFRunLoopRemoveTimer(_runLoop, timer, _kCFRunLoopCommonModes);
		_CFRelease(timer);
	}

	return ret;
}

Status RunLoopData::run(TimeInterval ival, WakeupFlags wakeupFlags, TimeInterval wakeupTimeout) {
	RunContext ctx;
	ctx.mode = RunContext::Run;
	ctx.runWakeupFlags = wakeupFlags;

	// set timer then run
	_CFRunLoopTimerContext context{
		.version = 0,
		.info = &ctx,
		.retain = nullptr,
		.release = nullptr,
		.copyDescription = nullptr,
	};

	_CFRunLoopTimerRef timer = nullptr;
	if (ival && ival != TimeInterval::Infinite) {
		timer = _CFRunLoopTimerCreate(_kCFAllocatorDefault,
				_CFAbsoluteTimeGetCurrent() + ival.toDoubleSeconds(), 0, 0, 0,
				&RunLoopData_terminate, &context);
		_CFRunLoopAddTimer(_runLoop, timer, _kCFRunLoopCommonModes);
	}

	while (ctx.state == RunContext::Running) { enter(&ctx, ival); }

	if (timer) {
		_CFRunLoopRemoveTimer(_runLoop, timer, _kCFRunLoopCommonModes);
		_CFRelease(timer);
	}

	return ctx.wakeupStatus;
}

Status RunLoopData::wakeup(WakeupFlags flags) {
	auto refId = sprt::retain(_queue);
	_CFRunLoopPerformBlock(_runLoop, _kCFRunLoopCommonModes, ^{
	  stopContext(nullptr, flags, true);
	  sprt::release(_queue, refId);
	});
	_CFRunLoopWakeUp(_runLoop);
	return Status::Ok;
}

void RunLoopData::cancel() {
	// we do not need to explicitly stop RunContext, if we on main thread, and we don't have one
	if (_data->_threadId != dispatch::Thread::getCurrentThreadId() || _runContext) {
		auto refId = sprt::retain(_queue);
		_CFRunLoopPerformBlock(_runLoop, _kCFRunLoopCommonModes, ^{
		  stopRootContext(WakeupFlags::ContextDefault, true);
		  sprt::release(_queue, refId);
		});
		_CFRunLoopWakeUp(_runLoop);
	}
}

RunLoopData::RunLoopData(QueueRef *q, Queue::Data *data, const QueueInfo &info)
: PlatformQueueData(q, data, info.flags) {
	_stopContext = [](RunContext *ctx) {
		auto q = static_cast<RunLoopData *>(ctx->queue);
		_CFRunLoopStop(q->_runLoop);
	};

	_runLoop = _CFRunLoopGetCurrent();
	_runMode = _CFStringCreateWithUTF8String(nullptr, "org.stappler.event.DefaultRunMode");

	_CFRunLoopAddCommonMode(_runLoop, _runMode);
}

#if SPRT_MACOS
struct RunLoopData::SocketBridge {
	// CFFileDescriptor is available on macOS, including when compiled with the open SDK.
	// Resolve this small ABI at runtime so source setup can fail without disabling CFRunLoop.
	struct Context {
		intptr_t version = 0;
		void *info = nullptr;
		const void *(*retain)(const void *) = nullptr;
		void (*release)(const void *) = nullptr;
		const void *(*describe)(const void *) = nullptr;
	};
	using Callback = void (*)(void *, uintptr_t, void *);
	void *(*create)(const void *, int, unsigned char, Callback, const Context *) = nullptr;
	void *(*sourceCreate)(const void *, void *, intptr_t) = nullptr;
	void (*enable)(void *, uintptr_t) = nullptr;
	void (*invalidate)(void *) = nullptr;
	void (*addSource)(void *, void *, const void *) = nullptr;
	void (*removeSource)(void *, void *, const void *) = nullptr;
	RunLoopData *owner = nullptr;
	int fd = -1;
	void *descriptor = nullptr;
	void *source = nullptr;

	struct Registration {
		RunLoopSocketHandle *handle;
		uint8_t filters;
	};
	sprt::__malloc_map<uintptr_t, Registration> sockets;
	uintptr_t sequence = 0;

	~SocketBridge() {
		if (descriptor) { invalidate(descriptor); }
		if (source) {
			removeSource(owner->_runLoop, source, _kCFRunLoopCommonModes);
			_CFRelease(source);
		}
		if (descriptor) { _CFRelease(descriptor); }
		if (fd >= 0) { ::close(fd); }
	}

	bool init(RunLoopData *loop) {
		owner = loop;
		auto process = ::dlopen(nullptr, RTLD_LAZY);
		if (!process) { return false; }
		auto resolve = [process](auto &fn, const char *name) {
			fn = reinterpret_cast<sprt::remove_reference_t<decltype(fn)>>(::dlsym(process, name));
			return fn != nullptr;
		};
		const bool available = resolve(create, "CFFileDescriptorCreate")
				&& resolve(sourceCreate, "CFFileDescriptorCreateRunLoopSource")
				&& resolve(enable, "CFFileDescriptorEnableCallBacks")
				&& resolve(invalidate, "CFFileDescriptorInvalidate")
				&& resolve(addSource, "CFRunLoopAddSource")
				&& resolve(removeSource, "CFRunLoopRemoveSource");
		::dlclose(process);
		if (!available) { return false; }
		fd = kqueue();
		if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) { return false; }
		Context context;
		context.info = this;
		descriptor = create(_kCFAllocatorDefault, fd, 0, [](void *, uintptr_t, void *info) {
			static_cast<SocketBridge *>(info)->ready();
		}, &context);
		if (!descriptor) { return false; }
		source = sourceCreate(_kCFAllocatorDefault, descriptor, 0);
		if (!source) { return false; }
		addSource(owner->_runLoop, source, _kCFRunLoopCommonModes);
		enable(descriptor, 1); // kCFFileDescriptorReadCallBack
		return true;
	}

	Status change(int socket, int16_t filter, uint16_t flags, uintptr_t key) {
		struct kevent event;
		EV_SET(&event, socket, filter, flags, 0, 0, reinterpret_cast<void *>(key));
		struct timespec timeout{};
		int result;
		do { result = kevent(fd, &event, 1, nullptr, 0, &timeout); }
		while (result < 0 && __sprt_errno == EINTR);
		return result == 0 ? Status::Ok : sprt::status::errnoToStatus(__sprt_errno);
	}

	void ready() {
		auto ref = sprt::retain(owner->_queue);
		struct kevent events[32];
		struct timespec timeout{};
		int count = kevent(fd, nullptr, 0, events, 32, &timeout);
		for (int i = 0; i < count; ++i) {
			const auto &event = events[i];
			const auto key = reinterpret_cast<uintptr_t>(event.udata);
			auto it = sockets.find(key);
			if (it == sockets.end()) { continue; }
			auto handle = Rc<RunLoopSocketHandle>(it->second.handle);
			NotifyData data;
			data.result = event.data;
			data.queueFlags = event.flags;
			data.userFlags = uint32_t(int32_t(event.filter));
			owner->notifySocket(handle, data);
		}
		enable(descriptor, 1);
		sprt::release(owner->_queue, ref);
	}
};

bool RunLoopData::initSocketBridge() {
	auto bridge = new (sprt::nothrow) SocketBridge;
	if (!bridge || !bridge->init(this)) {
		if (bridge) { sprt::__delete(bridge); }
		return false;
	}
	_socketBridge = bridge;
	return true;
}

void RunLoopData::notifySocket(RunLoopSocketHandle *handle, const NotifyData &data) {
	if (_runContext) { ++_runContext->nevents; }
	_data->notify(handle, data);
}

Status RunLoopData::armSocket(RunLoopSocketHandle *handle, RunLoopSocketSource *source) {
	auto &bridge = *_socketBridge;
	const bool write = hasFlag(source->flags, PollFlags::Out);
	const bool read = !write || hasFlag(source->flags, PollFlags::In);
	auto key = ++bridge.sequence;
	source->owner = this;
	source->key = key;
	auto &registration = bridge.sockets.try_emplace(key,
			SocketBridge::Registration{handle, 0}).first->second;
	for (const auto filter : {EVFILT_READ, EVFILT_WRITE}) {
		if (!(filter == EVFILT_READ ? read : write)) { continue; }
		auto status = bridge.change(source->fd, filter, EV_ADD | EV_CLEAR, key);
		if (status != Status::Ok) {
			disarmSocket(source);
			return status;
		}
		registration.filters |= filter == EVFILT_READ ? 1 : 2;
	}
	return Status::Ok;
}

void RunLoopData::disarmSocket(RunLoopSocketSource *source) {
	auto &bridge = *_socketBridge;
	auto it = bridge.sockets.find(source->key);
	if (it != bridge.sockets.end()) {
		auto filters = it->second.filters;
		bridge.sockets.erase(it);
		if (filters & 1) { bridge.change(source->fd, EVFILT_READ, EV_DELETE, 0); }
		if (filters & 2) { bridge.change(source->fd, EVFILT_WRITE, EV_DELETE, 0); }
	}
	source->key = 0;
	source->owner = nullptr;
}

void RunLoopSocketSource::cancel() {
	if (owner) { owner->disarmSocket(this); }
}

bool RunLoopSocketHandle::init(HandleClass *cl, int fd, PollFlags flags,
		CompletionHandle<PollHandle> &&cb) {
	if (!Handle::init(cl, sprt::move(cb))) { return false; }
	auto source = reinterpret_cast<RunLoopSocketSource *>(_data);
	source->fd = fd;
	source->flags = flags;
	return true;
}

Status RunLoopSocketHandle::rearm(RunLoopData *queue, RunLoopSocketSource *source) {
	auto status = prepareRearm();
	return status == Status::Ok ? queue->armSocket(this, source) : status;
}

Status RunLoopSocketHandle::disarm(RunLoopData *queue, RunLoopSocketSource *source) {
	auto status = prepareDisarm();
	if (status == Status::Ok) { queue->disarmSocket(source); }
	return status == Status::ErrorAlreadyPerformed ? Status::Ok : status;
}

void RunLoopSocketHandle::notify(RunLoopData *, RunLoopSocketSource *, const NotifyData &data) {
	if (_status != Status::Ok) { return; }
	auto flags = int32_t(data.userFlags) == EVFILT_WRITE ? PollFlags::Out : PollFlags::In;
	if (data.queueFlags & EV_EOF) { flags |= PollFlags::HungUp; }
	if ((data.queueFlags & EV_ERROR) || ((data.queueFlags & EV_EOF) && data.result < 0)) {
		flags |= PollFlags::Err;
	}
	sendCompletion(toInt(flags), Status::Ok);
}

NativeHandle RunLoopSocketHandle::getNativeHandle() const {
	return reinterpret_cast<const RunLoopSocketSource *>(_data)->fd;
}

bool RunLoopSocketHandle::reset(PollFlags flags) {
	reinterpret_cast<RunLoopSocketSource *>(_data)->flags = flags;
	return Handle::reset();
}
#endif

RunLoopData::~RunLoopData() {
#if SPRT_MACOS
	if (_socketBridge) { sprt::__delete(_socketBridge); }
#endif
	_CFRelease(_runMode);
	_runLoop = nullptr;
}

bool RunLoopTimerSource::init(const TimerInfo &info) {
	timeout = info.timeout;
	interval = info.interval;
	count = info.count;
	if (timeout != interval || count == 1) {
		//oneshot = true;
	}
	return true;
}

void RunLoopTimerSource::cancel() { }

double RunLoopTimerSource::getNextInterval() const {
	return value == 0 ? timeout.toDoubleSeconds() : interval.toDoubleSeconds();
}

bool RunLoopTimerHandle::init(HandleClass *cl, TimerInfo &&info) {
	static_assert(sizeof(RunLoopTimerSource) <= DataSize
			&& sprt::is_standard_layout<RunLoopTimerSource>::value);

	if (!TimerHandle::init(cl, info.completion)) {
		return false;
	}

	if (info.count == 1) {
		info.interval = info.timeout;
	} else if (!info.timeout) {
		info.timeout = info.interval;
	}

	auto source = new (_data) RunLoopTimerSource();
	return source->init(info);
}

Status RunLoopTimerHandle::rearm(RunLoopData *queue, RunLoopTimerSource *source) {
	auto status = prepareRearm();
	if (status == Status::Ok) {
		queue->addTimer(this, source);
	}
	return status;
}

Status RunLoopTimerHandle::disarm(RunLoopData *queue, RunLoopTimerSource *source) {
	auto status = prepareDisarm();
	if (status == Status::Ok) {
		queue->removeTimer(this, source);
		++_timeline;
	} else if (status == Status::ErrorAlreadyPerformed) {
		return Status::Ok;
	}
	return status;
}

void RunLoopTimerHandle::notify(RunLoopData *queue, RunLoopTimerSource *source,
		const NotifyData &data) {
	if (_status != Status::Ok) {
		return;
	}

	auto count = source->count;
	auto current = source->value;

	++current;
	source->value = current;

	if (count == TimerInfo::Infinite || current < count) {
		_status = Status::Ok;
	} else {
		cancel(Status::Done, source->value);
		return;
	}

	sendCompletion(current, _status == Status::Suspended ? Status::Ok : _status);
}

bool RunLoopTimerHandle::reset(TimerInfo &&info) {
	if (info.completion) {
		_completion = move(info.completion);
		_userdata = nullptr;
	}

	auto source = reinterpret_cast<RunLoopTimerSource *>(_data);
	return source->init(info) && Handle::reset();
}

bool RunLoopThreadSource::init() { return true; }

void RunLoopThreadSource::cancel() { }

bool RunLoopThreadHandle::init(HandleClass *cl) {
	static_assert(sizeof(RunLoopThreadSource) <= DataSize
			&& sprt::is_standard_layout<RunLoopThreadSource>::value);

	if (!ThreadHandle::init(cl)) {
		return false;
	}

	auto source = new (_data) RunLoopThreadSource();
	return source->init();
}

Status RunLoopThreadHandle::rearm(RunLoopData *queue, RunLoopThreadSource *source) {
	return prepareRearm();
}

Status RunLoopThreadHandle::disarm(RunLoopData *queue, RunLoopThreadSource *source) {
	return prepareDisarm();
}

void RunLoopThreadHandle::notify(RunLoopData *queue, RunLoopThreadSource *source,
		const NotifyData &data) {
	if (_status != Status::Ok) {
		return; // just exit
	}

	auto performUnlock = [&] { performAll([&](uint32_t count) { _mutex.unlock(); }); };

	if (data.result > 0) {
		if constexpr (RUNLOOP_THREAD_NONBLOCK) {
			if (_mutex.try_lock()) {
				performUnlock();
			}
		} else {
			_mutex.lock();
			performUnlock();
		}
	} else {
		cancel(data.result == 0 ? Status::Done : Status(data.result));
	}
}

Status RunLoopThreadHandle::perform(Rc<Task> &&task) {
	auto q = reinterpret_cast<RunLoopData *>(_class->info->data->_platformQueue);
	sprt::unique_lock lock(_mutex);
	_outputQueue.emplace_back(move(task));

	NotifyData n{1, 0, 0};
	q->trigger(this, n);
	return Status::Ok;
}

Status RunLoopThreadHandle::perform(dispatch::Function<void()> &&func, Ref *target,
		StringView tag) {
	auto q = reinterpret_cast<RunLoopData *>(_class->info->data->_platformQueue);

	sprt::unique_lock lock(_mutex);
	_outputCallbacks.emplace_back(CallbackInfo{sprt::move(func), target, tag});

	NotifyData n{1, 0, 0};
	q->trigger(this, n);
	return Status::Ok;
}

bool RunLoopProcessHandle::init(HandleClass *cl, int pid, bool group,
		CompletionHandle<ProcessHandle> &&c) {
	if (!Handle::init(cl, move(c))) {
		return false;
	}
	_pid = pid;
	_group = group;
	return true;
}

void RunLoopProcessHandle::start() {
	auto qdata = _class->info->data;

	// A small repeating reactor timer drives both reading and reaping. 1ms keeps the
	// output near-live while costing only a non-blocking read + waitpid() per fire
	// (cheap no-ops while the child has nothing to say). The driver is a separate,
	// reactor-suspendable handle: a graceful wakeup suspends it alongside this one.
	TimerInfo tinfo;
	tinfo.timeout = TimeInterval::milliseconds(1);
	tinfo.interval = TimeInterval::milliseconds(1);
	tinfo.count = TimerInfo::Infinite;
	tinfo.completion = TimerInfo::Completion::create<RunLoopProcessHandle>(this,
			[](RunLoopProcessHandle *self, TimerHandle *, uint32_t, Status status) {
		if (status == Status::Ok) {
			self->poll();
		}
	});

	auto timer = qdata->scheduleTimer(sprt::move(tinfo));
	if (!timer) {
		// the RunLoop backend always provides a timer factory, so this is effectively
		// unreachable; finish defensively rather than poll a child that can never be reaped
		_exitCode = -1;
		finish();
		return;
	}
	_driver = timer;
	qdata->runHandle(timer.get());
}

void RunLoopProcessHandle::poll() {
	if (_finishing) {
		return;
	}

	auto state = static_cast<ProcessState *>(getUserdata());

	// drain whatever the child has produced so far (non-blocking; loops to EAGAIN/EOF)
	if (state && state->readFd >= 0) {
		drainProcessPipe(state->readFd, state);
	}

	// has the child terminated? WNOHANG reaps the zombie when it has, returns 0 while
	// it still runs, and -1 (ECHILD) if it is already gone
	int status = 0;
	auto r = ::waitpid(_pid, &status, RunLoopWaitNoHang);
	if (r == 0) {
		return; // still running; poll again on the next fire
	}
	_reaped = true; // reaped here: terminate() must not kill a recycled pid
	_exitCode = (r > 0) ? decodeWaitStatus(status) : -1;

	// flush any bytes buffered in the pipe at exit, then stop reading
	if (state && state->readFd >= 0) {
		drainProcessPipe(state->readFd, state);
		::close(state->readFd);
		state->readFd = -1;
	}

	finish();
}

void RunLoopProcessHandle::finish() {
	if (_finishing) {
		return;
	}
	_finishing = true;

	// Defer the completion out of the driver-timer callback: cancel(Done) stops the
	// driver, which must not happen on the timer's own notify stack. perform() runs
	// the cancel in this cycle's runAllTasks, after the callback unwinds; the captured
	// Rc keeps this handle alive until then. Mirrors FileState::finalizeChannel.
	auto qdata = _class->info->data;
	Rc<ProcessHandle> self(this);
	auto code = uint32_t(_exitCode);
	if (qdata->perform([self, code]() { self->cancel(Status::Done, code); }, this) != Status::Ok) {
		// not inside a notify cycle: complete directly
		cancel(Status::Done, code);
	}
}

void RunLoopProcessHandle::terminate() {
	_finishing = true;
	if (_driver) {
		_driver->cancel();
		_driver = nullptr;
	}
	auto state = static_cast<ProcessState *>(getUserdata());
	if (state && state->readFd >= 0) {
		::close(state->readFd);
		state->readFd = -1;
	}
	// If the handle is cancelled while the child is still running (poll() never reaped
	// it), terminate and reap it so it neither outlives its handle nor leaks a zombie.
	// `_reaped` guards against signalling an already-reaped (recycled) pid.
	if (!_reaped && _pid > 0) {
		killProcessChild(_pid, _group);
		_reaped = true;
	}
}

NativeHandle RunLoopProcessHandle::getNativeHandle() const { return _pid; }

void setupRunLoopProcessHandleClass(QueueHandleClassInfo *info, HandleClass *cl) {
	cl->info = info;
	cl->createFn = HandleClass::create;
	cl->destroyFn = HandleClass::destroy;

	cl->runFn = [](HandleClass *cl, Handle *handle, uint8_t data[Handle::DataSize]) {
		static_cast<RunLoopProcessHandle *>(handle)->start();
		return HandleClass::run(cl, handle, data);
	};

	// Plain bookkeeping (like the inline file handle): the driver timer is itself a
	// suspendable handle, so a graceful wakeup suspends it directly; marking this
	// handle resumable is what keeps it alive in the queue's _suspendableHandles set
	// until it completes. Teardown happens in cancelFn, not here.
	cl->suspendFn = HandleClass::suspend;
	cl->resumeFn = HandleClass::resume;

	cl->cancelFn = [](HandleClass *cl, Handle *handle, uint8_t data[Handle::DataSize], Status st) {
		static_cast<RunLoopProcessHandle *>(handle)->terminate();
		return HandleClass::cancel(cl, handle, data, st);
	};
}

Rc<ProcessHandle> spawnProcessRunLoop(QueueData *data, HandleClass *processClass, ProcessInfo &&info,
		Ref *ref) {
	int pid = -1;
	int readFd = -1;
	auto group = hasFlag(info.flags, ProcessFlags::KillProcessTree);
	if (!posixSpawnPipe(info.command, &pid, &readFd, group)) {
		return nullptr;
	}

	auto state = Rc<ProcessState>::alloc();
	state->reader = sprt::move(info.reader);
	state->userRef = ref;
	state->readFd = readFd;

	auto proc =
			Rc<RunLoopProcessHandle>::create(processClass, pid, group, sprt::move(info.completion));
	if (!proc) {
		::close(readFd);
		int status = 0;
		::waitpid(pid, &status, 0);
		return nullptr;
	}

	// the process handle owns ProcessState (userdata); the timer-driven reader/reaper
	// is created when the handle is run (runFn -> start())
	proc->setUserdata(state);
	return proc;
}

} // namespace sprt::dispatch
