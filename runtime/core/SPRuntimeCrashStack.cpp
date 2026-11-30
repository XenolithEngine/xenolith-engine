// SPDX-License-Identifier: MIT

#define __SPRT_BUILD 1
#include <sprt/runtime/platform.h>
#include <sprt/cxx/atomic>

#if SPRT_LINUX
#include <features.h>
#endif
#if SPRT_LINUX && defined(__GLIBC__)
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace sprt {

#if SPRT_LINUX && defined(__GLIBC__)
namespace {
constexpr size_t StackSize = 128 * 1'024;
atomic<bool> s_enabled{false};
struct Stack {
	void *mapping = nullptr;
	size_t length = 0;
	stack_t previous{};
};
thread_local Stack t_stack;
} // namespace
#endif

namespace crash {
SPRT_API void setThreadStacksEnabled(bool enabled) {
#if SPRT_LINUX && defined(__GLIBC__)
	s_enabled.store(enabled, memory_order_release);
#endif
}
} // namespace crash

bool registerCrashThread() {
#if SPRT_LINUX && defined(__GLIBC__)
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
		return previous.ss_size >= size_t(MINSIGSTKSZ);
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
	return true;
#else
	return false;
#endif
}

void unregisterCrashThread() {
#if SPRT_LINUX && defined(__GLIBC__)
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
