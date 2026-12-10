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

#ifndef XENOLITH_CORE_XLCOREINPUTTRACE_H_
#define XENOLITH_CORE_XLCOREINPUTTRACE_H_

#include "XLCommon.h"
#include "SPPlatform.h"
#include <sprt/runtime/window/input.h>

namespace STAPPLER_VERSIONIZED stappler::xenolith::core {

struct SP_PUBLIC InputTraceSample {
	sprt::window::InputEventTrace source;
	uint32_t id = 0, event = 0;
	uint64_t dispatched = 0, handled = 0, acquired = 0, visitBegin = 0, commandsReady = 0;
};

struct SP_PUBLIC ImageTraceTiming {
	uint64_t serial = 0, deadline = 0, wake = 0, run = 0, convert = 0, converted = 0;
	uint64_t runDone = 0, mailbox = 0, consumed = 0;
	uint64_t uploadBegin = 0, uploadDone = 0;
};

class SP_PUBLIC InputTraceBatch : public Ref {
public:
	static constexpr size_t MaxSamples = 64;
	static void retainContact(Vector<InputTraceSample> &states, const InputTraceSample &sample,
			uint32_t &overflow) {
		auto it = sprt::find_if(states.begin(), states.end(),
				[&](const auto &v) { return v.id == sample.id; });
		if (it != states.end()) {
			*it = sample;
		} else if (states.size() < MaxSamples) {
			states.emplace_back(sample);
		} else {
			*sprt::min_element(states.begin(), states.end(), [](const auto &a, const auto &b) {
				return a.source.origin < b.source.origin;
			}) = sample;
			if (overflow != maxOf<uint32_t>()) {
				++overflow;
			}
		}
	}
	static void expire(Vector<InputTraceSample> &states, uint64_t now) {
		states.erase(sprt::remove_if(states.begin(), states.end(),
							 [now](const auto &v) {
			if (v.source.until) {
				return now > v.source.until && now - v.source.until > 500'000'000;
			}
			return now > v.source.native && now - v.source.native > 120'000'000'000;
		}),
				states.end());
	}
	Vector<InputTraceSample> samples;
	void markSubmitted() {
		if (!samples.empty() && !samples.front().commandsReady) {
			const auto now = sp::platform::nanoclock(ClockType::Monotonic);
			for (auto &sample : samples) { sample.commandsReady = now; }
		}
	}
	uint64_t sent = 0, committed = 0;
	ImageTraceTiming image;
	uint32_t overflow = 0;
};

} // namespace stappler::xenolith::core

#endif
