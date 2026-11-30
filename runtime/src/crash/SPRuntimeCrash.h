// SPDX-License-Identifier: MIT
#ifndef RUNTIME_SRC_CRASH_SPRUNTIMECRASH_H_
#define RUNTIME_SRC_CRASH_SPRUNTIMECRASH_H_

#include <sprt/runtime/platform.h>

namespace sprt::crash {

SPRT_LOCAL void initializeCapture(const CrashConfig &);
SPRT_LOCAL void terminateCapture();

// Implemented in runtime_core so thread creation has no dependency on runtime.
SPRT_API void setThreadStacksEnabled(bool);

} // namespace sprt::crash

#endif
