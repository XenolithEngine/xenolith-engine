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

#ifndef RUNTIME_INCLUDE_SPRT_RUNTIME_MINIDUMP_H_
#define RUNTIME_INCLUDE_SPRT_RUNTIME_MINIDUMP_H_

#include <sprt/runtime/stringview.h>

namespace sprt::crash {

inline constexpr uint32_t MinidumpSignature = 0x504d'444d;
inline constexpr uint16_t MinidumpVersion = 0xa793;
inline constexpr uint64_t MinidumpFullMemory = 2;
inline constexpr uint64_t MinidumpFullMemoryInfo = 0x800;
inline constexpr size_t MaxCoverageReason = 192;
inline constexpr StringView MinidumpComment = "Stappler/1 ";

enum class Stream : uint32_t {
	Threads = 3,
	Modules = 4,
	Memory = 5,
	Exception = 6,
	System = 7,
	Memory64 = 9,
	Comment = 10,
	MemoryInfo = 16,
};

enum class Architecture : uint16_t {
	X86_64 = 9,
	Arm64 = 12
};
enum class Platform : uint32_t {
	Windows = 2,
	MacOS = 0x8101,
	Linux = 0x8201,
	Android = 0x8203
};
enum class Coverage : uint8_t {
	Unknown,
	Mini,
	Full,
	Partial,
	Emergency
};

struct Registers {
	uint64_t pc = 0;
	uint64_t sp = 0;
	// AMD64: RAX, RCX, RDX, RBX, RSP (from sp), RBP, RSI, RDI, R8 through R15.
	// ARM64: X0 through X30.
	uint64_t integer[31] = {};
	uint32_t flags = 0;
	uint16_t codeSegment = 0; // AMD64 CS
	uint16_t stackSegment = 0; // AMD64 SS
};

constexpr size_t contextSize(Architecture arch) {
	switch (arch) {
	case Architecture::X86_64: return 1'232;
	case Architecture::Arm64: return 912;
	}
	return 0;
}

struct MemoryRange {
	uint64_t address = 0;
	uint64_t size = 0;
};

struct MemoryRegion {
	MemoryRange range;
	uint32_t protection = 0;
	uint32_t state = 0;
	uint32_t type = 0;
	uint64_t allocationBase = 0;
	uint32_t allocationProtection = 0;
};

struct Thread {
	uint32_t id = 0;
	Registers registers;
	MemoryRange stack;
	BytesView nativeContext = {}; // Optional fixed-size Windows AMD64 CONTEXT.
};

struct Module {
	uint64_t base = 0;
	uint32_t size = 0;
	uint32_t timestamp = 0;
	SpanView<char16_t> name;
	// Complete CodeView record, including its signature.
	BytesView codeView;
};

struct Exception {
	uint32_t threadId = 0;
	uint32_t code = 0;
	uint64_t instruction = 0;
	SpanView<uint64_t> parameters;
	uint32_t flags = 0;
};

struct Snapshot {
	Architecture architecture = Architecture::X86_64;
	Platform platform = Platform::Linux;
	Coverage coverage = Coverage::Mini;
	StringView coverageReason; // Optional printable ASCII for partial or emergency captures.
	uint32_t timestamp = 0;
	uint32_t osMajor = 0;
	uint32_t osMinor = 0;
	uint32_t osBuild = 0;
	Exception exception;
	SpanView<Thread> threads;
	SpanView<Module> modules;
	SpanView<MemoryRegion> regions;
	SpanView<MemoryRange> memory;
};

// Each callback transfers exactly size bytes on success. All views are borrowed for the call.
using ReadBytes = bool (*)(void *, uint64_t offset, uint8_t *, size_t size);
using WriteBytes = bool (*)(void *, uint64_t offset, const uint8_t *, size_t size);

struct SnapshotMemory {
	void *data = nullptr;
	ReadBytes read = nullptr; // offset is a virtual address
};
struct DumpOutput {
	void *data = nullptr;
	WriteBytes write = nullptr; // offset is relative to the start of a new, empty file
};

// A failed write must be discarded by the caller. The header is written last.
SPRT_API bool writeMinidump(const Snapshot &, SnapshotMemory, DumpOutput);

// Size of the prefix for a wide dump with room for up to the specified number of ranges.
SPRT_API uint64_t measureMinidumpPrefix(const Snapshot &, uint32_t rangeCapacity);
// The concatenated Memory64 payload is already in the output at payloadOffset.
SPRT_API bool finishMinidump(const Snapshot &, SnapshotMemory stacks, DumpOutput,
		uint64_t payloadOffset);

} // namespace sprt::crash

#endif
