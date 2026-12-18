#pragma once

#include "XLCore.h"

#if SPRT_TAU
extern "C" uint64_t tau_wm_compose_trace_clock() __attribute__((weak));
extern "C" void tau_wm_compose_trace_mark(uint64_t, unsigned) __attribute__((weak));
extern "C" bool tau_wm_compose_prepared() __attribute__((weak));
#endif

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

enum class ComposeMark : unsigned {
	Input, LocksRequested, LocksReady, CommandsQueued, CommandsStarted,
	CommandsRecorded, QueueRequested, QueueReady, Count
};

inline uint64_t composeClock() {
#if SPRT_TAU
	if (tau_wm_compose_trace_clock) { return tau_wm_compose_trace_clock(); }
#endif
	return 0;
}

inline void composeMark(uint64_t order, ComposeMark mark) {
#if SPRT_TAU
	if (tau_wm_compose_trace_mark) { tau_wm_compose_trace_mark(order, unsigned(mark)); }
#endif
}

} // namespace stappler::xenolith::core
