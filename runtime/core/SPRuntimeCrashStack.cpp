// SPDX-License-Identifier: MIT

#define __SPRT_BUILD 1
#include <sprt/runtime/platform.h>
#include <sprt/cxx/atomic>

#if SPRT_LINUX
#include <features.h>
#endif
#if (SPRT_LINUX && defined(__GLIBC__)) || SPRT_ANDROID || (SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__))
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#endif
#if SPRT_ANDROID
#include "../src/crash/SPRuntimeCrashAndroidThreads.h"
#include <sys/syscall.h>
#endif
#if SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
#include <sprt/wrappers/windows/dl_api.h>
#endif

namespace sprt {

#if (SPRT_LINUX && defined(__GLIBC__)) || SPRT_ANDROID || (SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__)) \
		|| (SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64)
namespace {
atomic<bool> s_enabled{false};
}
#endif

#if (SPRT_LINUX && defined(__GLIBC__)) || SPRT_ANDROID || (SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__))
namespace {
constexpr size_t StackSize = 128 * 1'024;

struct Stack {
	void *mapping = nullptr;
	size_t length = 0;
	stack_t previous{};
};
thread_local Stack t_stack;
#if SPRT_ANDROID
atomic<int> s_threads[crash::AndroidThreadLimit]{};
thread_local int t_slot = -1;

bool registerAndroidStack() {
	if (t_slot >= 0) {
		return true;
	}
	auto tid = int(::syscall(SYS_gettid));
	for (size_t i = 0; i < crash::AndroidThreadLimit; ++i) {
		int empty = 0;
		if (s_threads[i].compare_exchange_strong(empty, tid, memory_order_release,
				memory_order_relaxed)) {
			t_slot = int(i);
			return true;
		}
	}
	return false;
}
#endif
} // namespace
#endif

namespace crash {
#if SPRT_ANDROID
const atomic<int> *androidCrashThreads() { return s_threads; }
#endif
SPRT_API void setThreadStacksEnabled(bool enabled) {
#if (SPRT_LINUX && defined(__GLIBC__)) || SPRT_ANDROID || (SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__)) \
		|| (SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64)
	s_enabled.store(enabled, memory_order_release);
#endif
}
} // namespace crash

bool registerCrashThread() {
#if (SPRT_LINUX && defined(__GLIBC__)) || SPRT_ANDROID || (SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__))
	if (t_stack.mapping) {
		return true;
	}
	if (!s_enabled.load(memory_order_acquire)) {
		return false;
	}
	stack_t previous{};
	if (::sigaltstack(nullptr, &previous) != 0) {
		return false;
	}
	if ((previous.ss_flags & SS_DISABLE) == 0) {
		return previous.ss_size >= size_t(MINSIGSTKSZ)
#if SPRT_ANDROID
				&& registerAndroidStack()
#endif
				;
	}
	auto page = ::sysconf(_SC_PAGESIZE);
	if (page <= 0) {
		return false;
	}
	auto size = StackSize + size_t(page);
	auto memory = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (memory == MAP_FAILED) {
		return false;
	}
	if (::mprotect(memory, size_t(page), PROT_NONE) != 0) {
		::munmap(memory, size);
		return false;
	}
	stack_t stack{};
	stack.ss_sp = static_cast<char *>(memory) + page;
	stack.ss_size = StackSize;
	if (::sigaltstack(&stack, nullptr) != 0) {
		::munmap(memory, size);
		return false;
	}
	t_stack = {memory, size, previous};
#if SPRT_ANDROID
	if (!registerAndroidStack()) {
		unregisterCrashThread();
		return false;
	}
#endif
	return true;
#elif SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
	if (!s_enabled.load(memory_order_acquire)) {
		return false;
	}
	ULONG size = 64 * 1'024;
	using StackGuarantee = BOOL (WINAPI *)(PULONG);
	auto proc = reinterpret_cast<StackGuarantee>(
			GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadStackGuarantee"));
	return proc && proc(&size);
#else
	return false;
#endif
}

void unregisterCrashThread() {
#if SPRT_ANDROID
	if (t_slot >= 0) {
		s_threads[t_slot].store(0, memory_order_release);
		t_slot = -1;
	}
#endif
#if (SPRT_LINUX && defined(__GLIBC__)) || SPRT_ANDROID || (SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__))
	if (!t_stack.mapping) {
		return;
	}
	stack_t current{};
	if (::sigaltstack(nullptr, &current) != 0) {
		return;
	}
	if (current.ss_sp == static_cast<char *>(t_stack.mapping) + t_stack.length - StackSize
			&& ::sigaltstack(&t_stack.previous, nullptr) != 0) {
		return;
	}
	::munmap(t_stack.mapping, t_stack.length);
	t_stack = {};
#endif
}

} // namespace sprt
