// SPDX-License-Identifier: MIT
#ifndef RUNTIME_SRC_CRASH_SPRUNTIMECRASHANDROIDTHREADS_H_
#define RUNTIME_SRC_CRASH_SPRUNTIMECRASHANDROIDTHREADS_H_

#include <sprt/cxx/atomic>

namespace sprt::crash {
inline constexpr size_t AndroidThreadLimit = 128;
SPRT_API const atomic<int> *androidCrashThreads();
} // namespace sprt::crash
#endif
