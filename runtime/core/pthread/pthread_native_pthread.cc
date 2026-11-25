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

#define __SPRT_BUILD 1

/* SPRT pthread implementation over native pthreads */

#include "pthread_impl.h"

#include <pthread.h>

#if SPRT_HOSTED_RTOS
// NuttX declares SCHED_RR/SCHED_FIFO/SCHED_OTHER and struct sched_param in
// <sched.h>, same as Linux; pthread.h alone does not pull it.
#include <sched.h>
#endif

#if SPRT_APPLE
#include <mach/port.h>
#endif

extern "C" __attribute((weak)) void *__dso_handle;

#if SPRT_IOS
// iOS does not export __cxa_thread_atexit (only macOS' libSystem does). Register
// thread-local destructors through the underlying Darwin primitive _tlv_atexit -
// which __cxa_thread_atexit itself forwards to - available on both macOS and iOS.
__SPRT_C_FUNC void _tlv_atexit(void (*cb)(void *), void *obj) __SPRT_NOEXCEPT;
#else
__SPRT_C_FUNC int __cxa_thread_atexit(void (*cb)(void *), void *obj,
		void *dso_symbol) __SPRT_NOEXCEPT;
#endif

namespace sprt::_thread::native {

template <typename _Tp>
concept pointer = is_pointer_v<_Tp>;

template <typename T>
struct pthread_to_int { };

template <pointer T>
struct pthread_to_int<T> {
	static uintptr_t to_int(T pthread) { return reinterpret_cast<uintptr_t>(pthread); }
};

template <unsigned_integer T>
struct pthread_to_int<T> {
	static uintptr_t to_int(T pthread) { return pthread; }
};

template <signed_integer T>
struct pthread_to_int<T> {
	static uintptr_t to_int(T pthread) { return static_cast<make_unsigned_t<T>>(pthread); }
};

static __sprt_native_thread_id_t pthread_to_id(pthread_t pthread) {
	return pthread_to_int<pthread_t>::to_int(pthread);
}

static __sprt_native_thread_id_t __getNativeThreadId() { return pthread_to_id(pthread_self()); }

static void __doDestroy(void *cb) {
	auto dtor = reinterpret_cast<void (*)(void)>(cb);
	dtor();
}

static void __registerForDestruction(void (*cb)(void)) {
#if SPRT_IOS
	_tlv_atexit(__doDestroy, (void *)cb);
#else
	__cxa_thread_atexit(__doDestroy, (void *)cb, __dso_handle);
#endif
}

static int __createThread(thread_t *thread, const attr_t *__SPRT_RESTRICT attr,
		__thread_pool *pool) {
	pthread_attr_t pattr;
	pthread_attr_init(&pattr);

#if SPRT_EMBOX_UPSTREAM
	pthread_attr_setdetachstate(&pattr, PTHREAD_CREATE_JOINABLE);
#else
	pthread_attr_setdetachstate(&pattr, PTHREAD_CREATE_DETACHED);
#endif

	if (hasFlag(attr->attr, ThreadAttrFlags::ExplicitSched)) {
#ifndef SPRT_ANDROID
		pthread_attr_setinheritsched(&pattr, PTHREAD_EXPLICIT_SCHED);
#endif

		if (hasFlag(attr->attr, ThreadAttrFlags::PrioRR)) {
			pthread_attr_setschedpolicy(&pattr, SCHED_RR);
			struct sched_param param{attr->prio};
			pthread_attr_setschedparam(&pattr, &param);
		}
	} else {
#ifndef SPRT_ANDROID
		pthread_attr_setinheritsched(&pattr, PTHREAD_INHERIT_SCHED);
#endif
	}

	if (hasFlag(attr->attr, ThreadAttrFlags::GuardSizeCustomized)) {
#if !SPRT_EMBOX
		pthread_attr_setguardsize(&pattr, attr->guardSize);
#endif
	}

	if (hasFlag(attr->attr, ThreadAttrFlags::StackPointerCustomized)) {
		int result = pthread_attr_setstack(&pattr, attr->stack, attr->stackSize);
		if (result) {
			pthread_attr_destroy(&pattr);
			return result;
		}
	} else if (hasFlag(attr->attr, ThreadAttrFlags::StackSizeCustomized)) {
		int result = pthread_attr_setstacksize(&pattr, attr->stackSize);
		if (result) {
			pthread_attr_destroy(&pattr);
			return result;
		}
	}

	pthread_t pthread;
#if SPRT_HOSTED_RTOS
	// Do not hold the sprt pool mutex across pthread_create. The init task is
	// not a pthread; if the child runs immediately it takes that mutex in
	// registerThread() and the parent never deschedules → InternalInit wait
	// never completes.
	auto ret = pthread_create(&pthread, &pattr, __runthead, thread);
	if (ret == 0) {
		unique_lock globalLock(pool->mutex);
		__attachNativeThread(thread, reinterpret_cast<void *>(pthread), pthread_to_id(pthread),
				globalLock);
	}
#else
	unique_lock globalLock(pool->mutex);

	auto ret = pthread_create(&pthread, &pattr, __runthead, thread);
	if (ret == 0) {
		__attachNativeThread(thread, reinterpret_cast<void *>(pthread), pthread_to_id(pthread),
				globalLock);
		globalLock.unlock();
	}
#endif

	pthread_attr_destroy(&pattr);
	return ret;
}

static bool __initNativeHandle(thread_t *thread) {
	size_t stackSize = 0;
	void *stackptr = nullptr;

	thread->handle = reinterpret_cast<void *>((uintptr_t)pthread_self());

#if !SPRT_APPLE && !SPRT_HOSTED_RTOS
	pthread_attr_t attr;
	pthread_getattr_np(reinterpret_cast<pthread_t>(thread->handle),
			&attr); // Get current thread's actual attributes
	pthread_attr_getstack(&attr, &stackptr, &stackSize);
	// pthread_getattr_np allocates internal storage (e.g. the CPU affinity set);
	// it must be released with pthread_attr_destroy or it leaks per thread
	pthread_attr_destroy(&attr);
#endif

	int sched = 0;
	struct sched_param param;

	pthread_getschedparam((pthread_t)(uintptr_t)thread->handle, &sched, &param);

	switch (sched) {
	case SCHED_OTHER: thread->attr.attr &= ~ThreadAttrFlags::PrioMask; break;
	case SCHED_FIFO:
		thread->attr.attr &= ~ThreadAttrFlags::PrioMask;
		thread->attr.attr |= ThreadAttrFlags::PrioFifo;
		break;
	case SCHED_RR:
		thread->attr.attr &= ~ThreadAttrFlags::PrioMask;
		thread->attr.attr |= ThreadAttrFlags::PrioRR;
		break;
	}

	thread->dynamicPrio = thread->attr.prio = param.sched_priority;

	thread->attr.stack = stackptr;
	thread->attr.stackSize = static_cast<uint32_t>(stackSize);

	thread->lowStack = reinterpret_cast<uintptr_t>(stackptr);
	thread->highStack = thread->lowStack + stackSize;

	if (!hasFlag(thread->attr.attr, ThreadAttrFlags::Unmanaged)) {
		// if it's SPRT's thread, we need to setup async cancel to use it
#if !SPRT_ANDROID && !SPRT_HOSTED_RTOS
		int oldv = 0;
		if (pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &oldv) == 0
				&& pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, &oldv) == 0) {
			// set flag to notify, that thread can be cancelled with PTHREAD_CANCEL_ASYNCHRONOUS
			thread->attr.attr |= ThreadAttrFlags::CancelAsyncSupported;
		}
#endif
	}
	return true;
}

#if SPRT_EMBOX_UPSTREAM
static void __closeNativeHandle(void *handle) {
	if (handle) {
		pthread_detach(static_cast<pthread_t>(handle));
	}
}
static void __waitNativeThread(void *&handle) {
	if (handle) {
		pthread_join(static_cast<pthread_t>(handle), nullptr);
		handle = nullptr;
	}
}
#else
static void __closeNativeHandle(void *handle) { }
static void __waitNativeThread(void *) { }
#endif

static bool __isNativeHandleValid(thread_t *thread) { return thread->handle; }

static void __exitNativeThread(void *ret) { pthread_exit(ret); }

static int __applyThreadPrio(thread_t *thread, int32_t dprio) {
	struct sched_param param{dprio};

	int ipolicy = 0;

	auto policy = thread->attr.attr & ThreadAttrFlags::PrioMask;
	switch (policy) {
	case ThreadAttrFlags::PrioRR: ipolicy = SCHED_RR; break;
	case ThreadAttrFlags::PrioFifo: ipolicy = SCHED_FIFO; break;
	default: ipolicy = SCHED_OTHER; break;
	}

	return pthread_setschedparam((pthread_t)(uintptr_t)thread->handle, ipolicy, &param);
}

static int __cancelThreadAsync(thread_t *thread) {
#if SPRT_ANDROID
	return ENOSYS;
#else
	return pthread_cancel((pthread_t)(uintptr_t)thread->handle);
#endif
}

SPRT_UNUSED static bool validate_attr_setguardsize(size_t size) { return true; }

SPRT_UNUSED static bool validate_attr_setstacksize(size_t size) { return true; }

SPRT_UNUSED static bool validate_attr_setstack(void *, size_t) {
#if SPRT_EMBOX_UPSTREAM
	return false;
#else
	return true;
#endif
}

SPRT_UNUSED static bool validate_attr_setschedpolicy(int) { return true; }

SPRT_UNUSED static bool validate_attr_setschedparam(int) { return true; }

SPRT_UNUSED static bool validate_attr_setinheritsched(int) { return true; }

SPRT_UNUSED static bool validate_mutexattr_setprioceiling(int) { return true; }

SPRT_UNUSED static bool validate_mutexattr_setprotocol(int) { return true; }

SPRT_UNUSED static bool validate_mutexattr_setpshared(int v) {
	if (v == __SPRT_PTHREAD_PROCESS_SHARED) {
		return __sprt_sprt_qlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0
				&& __sprt_sprt_rlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0;
	}
	return true;
}

SPRT_UNUSED static bool validate_condattr_setclock(int clock) {
	switch (clock) {
	case __SPRT_CLOCK_REALTIME:
		return __sprt_sprt_qlock_supports(__SPRT_SPRT_LOCK_FLAG_CLOCK_REALTIME);
		break;
	case __SPRT_CLOCK_MONOTONIC: return true; break;
	}
	return true;
}

SPRT_UNUSED static bool validate_condattr_setpshared(int v) {
	if (v == __SPRT_PTHREAD_PROCESS_SHARED) {
		return __sprt_sprt_qlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0
				&& __sprt_sprt_rlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0;
	}
	return true;
}

SPRT_UNUSED static bool validate_rwlockattr_setpshared(int v) {
	if (v == __SPRT_PTHREAD_PROCESS_SHARED) {
		return __sprt_sprt_qlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0
				&& __sprt_sprt_rlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0;
	}
	return true;
}

SPRT_UNUSED static bool validate_barrierattr_setpshared(int v) {
	if (v == __SPRT_PTHREAD_PROCESS_SHARED) {
		return __sprt_sprt_qlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0
				&& __sprt_sprt_rlock_supports(__SPRT_SPRT_LOCK_FLAG_SHARED) == 0;
	}
	return true;
}

} // namespace sprt::_thread::native

namespace sprt::_thread {

int thread_t::getcpuclockid(__sprt_clockid_t *clock) const {
	if (!clock) {
		return EINVAL;
	}

#if SPRT_APPLE
	auto portId = pthread_mach_thread_np(pthread_self());
	if (portId == MACH_PORT_DEAD) {
		return ESRCH;
	}

	*clock = (static_cast<__sprt_clockid_t>(portId) & 0x7FFF'FFFF) | 0x8000'0000;
	return 0;
#elif SPRT_HOSTED_RTOS
	// NuttX has no pthread_getcpuclockid; return ENOSYS so the caller falls
	// back to a monotonic clock for CPU-time measurement.
	(void)handle;
	return ENOSYS;
#else
	clockid_t id = 0;
	auto ret = pthread_getcpuclockid((pthread_t)(uintptr_t)handle, &id);
	if (ret == 0) {
		*clock = static_cast<__sprt_clockid_t>(id);
		return 0;
	}
	return ret;
#endif
}

int thread_t::getaffinity(__SPRT_ID(size_t) n, __SPRT_ID(cpu_set_t) * set) {
#if SPRT_EMBOX
	// Embox's cpu_set_t is one word, bit i = core i; ours is Linux's array of
	// longs, so the first long carries it (BF-44).
	if (!set || n < sizeof(set->__bits[0])) {
		return EINVAL;
	}
	cpu_set_t mask = 0;
	auto ret = pthread_getaffinity_np((pthread_t)(uintptr_t)handle, sizeof(mask), &mask);
	if (ret == 0) {
		__builtin_memset(set, 0, n);
		set->__bits[0] = mask;
	}
	return ret;
#elif SPRT_ANDROID || SPRT_APPLE || SPRT_HOSTED_RTOS
	return ENOSYS;
#else
	return pthread_getaffinity_np((pthread_t)(uintptr_t)handle, n,
			reinterpret_cast<cpu_set_t *>(set));
#endif
}

int thread_t::setaffinity(__SPRT_ID(size_t) n, const __SPRT_ID(cpu_set_t) * set) {
#if SPRT_EMBOX
	if (!set || n < sizeof(set->__bits[0])) {
		return EINVAL;
	}
	cpu_set_t mask = (cpu_set_t)set->__bits[0];
	return pthread_setaffinity_np((pthread_t)(uintptr_t)handle, sizeof(mask), &mask);
#elif SPRT_ANDROID || SPRT_APPLE || SPRT_HOSTED_RTOS
	return ENOSYS;
#else
	return pthread_setaffinity_np((pthread_t)(uintptr_t)handle, n,
			reinterpret_cast<const cpu_set_t *>(set));
#endif
}

int thread_t::setname_native(const char *name) {
#if SPRT_APPLE
	return pthread_setname_np(name);
#elif SPRT_HOSTED_RTOS
	// NuttX has no pthread_setname_np; the task name is set via task_setname()
	// in <nuttx/sched.h>, but that needs the pid, not pthread_t. Skip for now.
	(void)name;
	return ENOSYS;
#else
	return pthread_setname_np((pthread_t)(uintptr_t)handle, name);
#endif
}

} // namespace sprt::_thread

#include <signal.h>

namespace sprt {

__SPRT_C_FUNC int __SPRT_ID(
		pthread_sigmask)(int how, const __SPRT_ID(sigset_t) * set, __SPRT_ID(sigset_t) * oldset) {
	return pthread_sigmask(how, (const sigset_t *)set, (sigset_t *)oldset);
}

} // namespace sprt
