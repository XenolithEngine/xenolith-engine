// SPDX-License-Identifier: MIT

#include "SPCommon.h"

#if SPRT_ANDROID \
		&& (__SPRT_ARCH_ID == __SPRT_ARCH_ID_AARCH64 || __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64)
#include <sprt/jni/env.h>
#include <sprt/runtime/platform.h>
#include <sprt/cxx/atomic>
#include <sprt/cxx/thread>
#include <sprt/c/__sprt_stdlib.h>
#include <pthread.h>
#include <signal.h>
#include <android/log.h>
#include <sprt/c/__sprt_unistd.h>
#include <unistd.h>

namespace {
sprt::atomic<bool> s_ready{false};

[[clang::noinline]]
void overflow(unsigned depth) {
	volatile uint8_t frame[1'024];
	frame[0] = depth;
	__asm__ volatile("" : : "r"(&frame[0]) : "memory");
	if (depth) {
		overflow(depth - 1);
	}
	__asm__ volatile("" : : "r"(&frame[0]) : "memory");
}

[[clang::noinline]]
void fault(volatile uint32_t *ptr) {
	*ptr = 42;
}

[[clang::noinline]]
void caller(volatile uint32_t *ptr) {
	fault(ptr);
	__asm__ volatile("" : : "r"(ptr) : "memory");
}

void *worker(void *data) {
	sprt::registerCrashThread();
	if (data) {
		sigset_t mask;
		::sigemptyset(&mask);
		::sigaddset(&mask, SIGURG);
		::pthread_sigmask(SIG_BLOCK, &mask, nullptr);
	}
	volatile uint64_t marker = 0x2eec'98cb'136d'7321;
	__android_log_print(ANDROID_LOG_INFO, "SPRTCrashFixture", "worker tid=%ld stack=%p",
			static_cast<long>(__sprt_gettid()), (void *)&marker);
	s_ready.store(true, sprt::memory_order_release);
	for (;;) { ::usleep(100'200); }
}
} // namespace

extern "C" JNIEXPORT void Java_org_stappler_xenolith_gui_CrashFixtureActivity_crash(JNIEnv *env,
		jclass, jstring scenario) {
	const char *chars = env->GetStringUTFChars(scenario, nullptr);
	if (!chars) {
		return;
	}
	auto mode = sprt::StringView(chars);
	if (mode == "normal") {
		env->ReleaseStringUTFChars(scenario, chars);
		return;
	}
	if (mode == "abort") {
		__sprt_abort();
	}
	if (mode == "overflow") {
		overflow(65'536);
	}
	pthread_t thread{};
	if (::pthread_create(&thread, nullptr, worker, mode == "blocked" ? &thread : nullptr) == 0) {
		for (unsigned i = 0; i < 200 && !s_ready.load(sprt::memory_order_acquire); ++i) {
			::usleep(1'000);
		}
	}
	env->ReleaseStringUTFChars(scenario, chars);
	caller(reinterpret_cast<volatile uint32_t *>(uintptr_t(0x10)));
}
#endif
