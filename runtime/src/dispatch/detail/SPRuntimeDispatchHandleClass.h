/**
 Copyright (c) 2025 Stappler LLC <admin@stappler.dev>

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

#ifndef RUNTIME_SRC_DISPATCH_DETAIL_SPRUNTIMEDISPATCHHANDLECLASS_H_
#define RUNTIME_SRC_DISPATCH_DETAIL_SPRUNTIMEDISPATCHHANDLECLASS_H_

#include <sprt/runtime/dispatch/handle.h>
#include <sprt/runtime/dispatch/queue.h>

namespace sprt::dispatch {

struct QueueData;

struct SPRT_API NotifyData {
	intptr_t result = 0;
	uint32_t queueFlags = 0;
	uint32_t userFlags = 0;
	// backend-specific routing pointer: the IOCP backend forwards lpOverlapped
	// here so a handle with several outstanding overlapped ops (socket RECV +
	// SEND) can tell which one completed; null elsewhere
	void *ptr = nullptr;
};

struct SPRT_API QueueHandleClassInfo {
	QueueRef *queue = nullptr;
	QueueData *data = nullptr;
	memory::pool_t *pool = nullptr;

	size_t runningHandles = 0;
	size_t suspendedHandles = 0;
	size_t registredHandles = 0;
};

struct SPRT_API HandleClass {
	static Status create(HandleClass *, Handle *, uint8_t[Handle::DataSize]);
	static Status destroy(HandleClass *, Handle *, uint8_t[Handle::DataSize]);

	static Status run(HandleClass *, Handle *, uint8_t[Handle::DataSize]);
	static Status cancel(HandleClass *, Handle *, uint8_t[Handle::DataSize], Status);

	static Status suspend(HandleClass *, Handle *, uint8_t[Handle::DataSize]);
	static Status resume(HandleClass *, Handle *, uint8_t[Handle::DataSize]);

	void addPending(Handle *origin, Handle *pending);

	QueueHandleClassInfo *info = nullptr;
	// Opt in when cancelFn can dispose an object before runFn registers it.
	bool cancelPending = false;

	Status (*createFn)(HandleClass *, Handle *, uint8_t[Handle::DataSize]) = &create;
	Status (*destroyFn)(HandleClass *, Handle *, uint8_t[Handle::DataSize]) = &destroy;

	// initial launcher
	Status (*runFn)(HandleClass *, Handle *, uint8_t[Handle::DataSize]) = &run;

	// cancellation (with Done or error), should launch pending handles
	Status (*cancelFn)(HandleClass *, Handle *, uint8_t[Handle::DataSize], Status) = &cancel;

	// suspend execution, if supported: Ok if the queue reports the suspension later (a graceful
	// wakeup waits for that report), Done if the handle is suspended already
	Status (*suspendFn)(HandleClass *, Handle *, uint8_t[Handle::DataSize]) = nullptr;

	// resume execution, if supported
	Status (*resumeFn)(HandleClass *, Handle *, uint8_t[Handle::DataSize]) = nullptr;

	void (*notifyFn)(HandleClass *, Handle *, uint8_t[Handle::DataSize],
			const NotifyData &) = nullptr;

	Queue::Map<Handle *, Queue::Vector<Rc<Handle>>> pendingHandles;

	size_t runningHandles = 0;
	size_t suspendedHandles = 0;
	size_t registredHandles = 0;
};

} // namespace sprt::dispatch

#endif /* RUNTIME_SRC_DISPATCH_DETAIL_SPRUNTIMEDISPATCHHANDLECLASS_H_ */
