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

#ifndef STAPPLER_CRASH_SPMINIDUMP_H_
#define STAPPLER_CRASH_SPMINIDUMP_H_

#include "SPCommon.h"
#include "SPMemory.h"
#include <sprt/runtime/minidump.h>

namespace STAPPLER_VERSIONIZED stappler::crash {

using sprt::crash::Architecture;
using sprt::crash::Coverage;
using sprt::crash::MemoryRange;
using sprt::crash::MemoryRegion;
using sprt::crash::Platform;
using sprt::crash::Registers;
using sprt::crash::Thread;

struct DumpInput {
	void *data = nullptr;
	sprt::crash::ReadBytes read = nullptr;
	uint64_t size = 0;
};

struct ModuleInfo {
	uint64_t base = 0;
	uint32_t size = 0;
	mem_std::Vector<char16_t> name;
	mem_std::Vector<uint8_t> codeView;
};

struct ExceptionInfo {
	uint32_t threadId = 0;
	uint32_t code = 0;
	uint64_t instruction = 0;
	Registers registers;
	mem_std::Vector<uint64_t> parameters;
	uint32_t flags = 0;
};

class SP_PUBLIC Minidump {
public:
	// The input must remain readable while the dump is in use.
	// On failure the previous dump remains available.
	bool open(DumpInput);
	bool readMemory(uint64_t address, uint8_t *, size_t size) const;
	// Returns the number of contiguous bytes available for a single read.
	uint64_t memoryAvailable(uint64_t address) const;
	mem_std::Vector<MemoryRange> getMemoryRanges() const;

	Architecture getArchitecture() const { return _architecture; }
	Platform getPlatform() const { return _platform; }
	Coverage getCoverage() const { return _coverage; }
	StringView getCoverageReason() const { return _coverageReason; }
	const ExceptionInfo &getException() const { return _exception; }
	SpanView<Thread> getThreads() const { return _threads; }
	SpanView<ModuleInfo> getModules() const { return _modules; }
	SpanView<MemoryRegion> getRegions() const { return _regions; }

private:
	struct Location {
		uint64_t offset = 0;
		uint64_t size = 0;
	};
	struct StoredRange {
		MemoryRange range;
		uint64_t offset;
	};

	bool parse();
	bool read(Location, uint8_t *) const;
	bool valid(Location) const;
	bool validPayload(Location) const;
	bool parseThreads(Location, bool stacksInWideMemory);
	bool parseModules(Location);
	bool parseMemory(Location, bool wide);
	bool parseRegions(Location);
	bool parseException(Location);
	bool readRegisters(Location, Registers &) const;

	DumpInput _input;
	Location _directory;
	Architecture _architecture = Architecture::X86_64;
	Platform _platform = Platform::Linux;
	Coverage _coverage = Coverage::Unknown;
	mem_std::String _coverageReason;
	ExceptionInfo _exception;
	mem_std::Vector<Thread> _threads;
	mem_std::Vector<ModuleInfo> _modules;
	mem_std::Vector<MemoryRegion> _regions;
	mem_std::Vector<StoredRange> _memory;
	mem_std::Vector<StoredRange> _wideMemory;
};

struct StackFrame {
	uint64_t pc = 0;
	uint64_t sp = 0;
	uint64_t moduleOffset = 0;
	mem_std::String module;
	mem_std::String function;
	mem_std::String source;
	uint32_t line = 0;
};

struct StackTrace {
	mem_std::Vector<StackFrame> frames;
	mem_std::String reason;
};

SP_PUBLIC StackTrace unwindWindows(const Minidump &, uint32_t thread, StringView symbolRoot);
SP_PUBLIC StackTrace unwindLinux(const Minidump &, uint32_t thread, StringView symbolRoot);
SP_PUBLIC StackTrace unwindMacOS(const Minidump &, uint32_t thread, StringView symbolRoot);

} // namespace stappler::crash

#endif
