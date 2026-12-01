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

#include <sprt/runtime/minidump.h>

namespace sprt::crash {

namespace {

void put(uint8_t *dst, uint64_t value, size_t size) {
	for (size_t i = 0; i < size; ++i) { dst[i] = uint8_t(value >> (8 * i)); }
}

void encodeContext(Architecture arch, const Registers &regs, uint8_t *out) {
	if (arch == Architecture::X86_64) {
		put(out + 48, 0x0010'0003, 4);
		put(out + 56, regs.codeSegment, 2);
		put(out + 66, regs.stackSegment, 2);
		put(out + 68, regs.flags, 4);
		for (size_t i = 0; i < 16; ++i) {
			put(out + 120 + i * 8, i == 4 ? regs.sp : regs.integer[i], 8);
		}
		put(out + 248, regs.pc, 8);
	} else {
		put(out, 0x0040'0003, 4);
		put(out + 4, regs.flags, 4);
		for (size_t i = 0; i < 31; ++i) { put(out + 8 + i * 8, regs.integer[i], 8); }
		put(out + 256, regs.sp, 8);
		put(out + 264, regs.pc, 8);
	}
}

StringView coverageName(Coverage coverage) {
	switch (coverage) {
	case Coverage::Mini: return "mini";
	case Coverage::Full: return "full";
	case Coverage::Partial: return "partial";
	case Coverage::Emergency: return "emergency";
	default: return {};
	}
}

struct Writer {
	const Snapshot &snapshot;
	SnapshotMemory memory;
	DumpOutput output;
	uint64_t next = 0;
	uint32_t count = 0;
	bool valid = true;
	bool measure = false;
	uint32_t rangeCapacity = 0;
	uint64_t storedPayload = 0;

	bool write(uint64_t offset, const uint8_t *bytes, size_t size) {
		if (!measure && valid && size) {
			valid = output.write(output.data, offset, bytes, size);
		}
		return valid;
	}

	uint32_t reserve(uint64_t size, uint64_t alignment = 4) {
		const auto offset = (next + alignment - 1) & ~(alignment - 1);
		if (offset > UINT32_MAX || size > UINT32_MAX - offset) {
			valid = false;
			return 0;
		}
		next = offset + size;
		return uint32_t(offset);
	}

	uint32_t append(const uint8_t *bytes, size_t size, uint64_t alignment = 4) {
		if (!size) {
			return 0;
		}
		auto offset = reserve(size, alignment);
		write(offset, bytes, size);
		return offset;
	}

	uint32_t stream(Stream type, uint32_t size) {
		auto offset = reserve(size);
		uint8_t dir[12] = {};
		put(dir, uint32_t(type), 4);
		put(dir + 4, size, 4);
		put(dir + 8, offset, 4);
		write(32 + 12 * count++, dir, sizeof(dir));
		return offset;
	}

	void copyMemory(uint64_t offset, MemoryRange range) {
		if (measure) {
			return;
		}
		uint8_t buffer[16 * 1'024];
		while (valid && range.size) {
			auto size = size_t(range.size < sizeof(buffer) ? range.size : sizeof(buffer));
			valid = memory.read && memory.read(memory.data, range.address, buffer, size);
			write(offset, buffer, size);
			offset += size;
			range.address += size;
			range.size -= size;
		}
	}

	bool run();
};

bool ordered(SpanView<MemoryRange> ranges) {
	uint64_t end = 0;
	for (const auto &range : ranges) {
		if (!range.size || range.address < end || range.size > UINT64_MAX - range.address) {
			return false;
		}
		end = range.address + range.size;
	}
	return true;
}

bool Writer::run() {
	const auto context = contextSize(snapshot.architecture);
	const auto name = coverageName(snapshot.coverage);
	const bool wide = snapshot.coverage == Coverage::Full
			|| (snapshot.coverage == Coverage::Partial && !snapshot.regions.empty());
	const bool emergency = snapshot.coverage == Coverage::Emergency;
	// Windows debuggers reject a MemoryListStream in a full-memory minidump.
	const bool stackStream = !emergency
			&& (snapshot.platform != Platform::Windows || snapshot.coverage != Coverage::Full);
	const auto reason = snapshot.coverageReason;
	if (reason.size() > MaxCoverageReason
			|| (!reason.empty() && !emergency && snapshot.coverage != Coverage::Partial)) {
		return false;
	}
	for (auto c : reason) {
		if (c < ' ' || c > '~') {
			return false;
		}
	}
	if ((!measure && !output.write) || !context || name.empty() || snapshot.threads.empty()
			|| (snapshot.platform != Platform::Windows && snapshot.platform != Platform::Linux
					&& snapshot.platform != Platform::Android && snapshot.platform != Platform::MacOS)
			|| snapshot.exception.parameters.size() > 15
			|| snapshot.threads.size() > (UINT32_MAX - 4) / 48
			|| snapshot.modules.size() > (UINT32_MAX - 4) / 108
			|| snapshot.regions.size() > (UINT32_MAX - 16) / 48
			|| snapshot.memory.size() > (UINT32_MAX - 16) / 16
			|| (!wide && (!snapshot.memory.empty() || !snapshot.regions.empty()))
			|| (emergency
					&& (snapshot.threads.size() != 1 || !snapshot.modules.empty()
							|| snapshot.threads[0].stack.size))
			|| !ordered(snapshot.memory)) {
		return false;
	}

	const uint32_t streams = (emergency ? 4 : 5) + (stackStream ? 1 : 0) + (wide ? 2 : 0);
	next = 32 + 12 * streams;

	uint8_t system[56] = {};
	put(system, uint16_t(snapshot.architecture), 2);
	put(system + 8, snapshot.osMajor, 4);
	put(system + 12, snapshot.osMinor, 4);
	put(system + 16, snapshot.osBuild, 4);
	put(system + 20, uint32_t(snapshot.platform), 4);
	write(stream(Stream::System, sizeof(system)), system, sizeof(system));

	auto threads = stream(Stream::Threads, uint32_t(4 + 48 * snapshot.threads.size()));
	uint8_t listCount[4];
	put(listCount, snapshot.threads.size(), 4);
	write(threads, listCount, sizeof(listCount));
	threads += 4;

	uint32_t exceptionContext = 0;
	uint32_t stacks = 0;
	for (const auto &thread : snapshot.threads) { stacks += thread.stack.size != 0; }
	auto stackList = stackStream ? stream(Stream::Memory, 4 + 16 * stacks) : 0;
	if (stackStream) {
		put(listCount, stacks, 4);
		write(stackList, listCount, sizeof(listCount));
		stackList += 4;
	}
	for (const auto &thread : snapshot.threads) {
		if (thread.stack.size > UINT32_MAX
				|| thread.stack.size > UINT64_MAX - thread.stack.address) {
			return false;
		}
		uint8_t registers[1'232] = {};
		if (!thread.nativeContext.empty()) {
			if (snapshot.platform != Platform::Windows || snapshot.architecture != Architecture::X86_64
					|| thread.nativeContext.size() != context) {
				return false;
			}
		} else {
			encodeContext(snapshot.architecture, thread.registers, registers);
		}
		auto registerOffset = thread.nativeContext.empty() ? append(registers, context)
				: append(thread.nativeContext.data(), context, 16);

		uint8_t entry[48] = {};
		put(entry, thread.id, 4);
		if (thread.stack.size) {
			auto stackOffset = reserve(thread.stack.size);
			copyMemory(stackOffset, thread.stack);
			put(entry + 24, thread.stack.address, 8);
			put(entry + 32, thread.stack.size, 4);
			put(entry + 36, stackOffset, 4);
			if (stackStream) {
				write(stackList, entry + 24, 16);
				stackList += 16;
			}
		}
		put(entry + 40, context, 4);
		put(entry + 44, registerOffset, 4);
		write(threads, entry, sizeof(entry));
		threads += sizeof(entry);
		if (thread.id == snapshot.exception.threadId) {
			if (exceptionContext) {
				return false;
			}
			exceptionContext = registerOffset;
		}
	}
	if (!exceptionContext) {
		return false;
	}

	uint8_t exception[168] = {};
	put(exception, snapshot.exception.threadId, 4);
	put(exception + 8, snapshot.exception.code, 4);
	put(exception + 12, snapshot.exception.flags, 4);
	put(exception + 24, snapshot.exception.instruction, 8);
	put(exception + 32, snapshot.exception.parameters.size(), 4);
	for (size_t i = 0; i < snapshot.exception.parameters.size(); ++i) {
		put(exception + 40 + 8 * i, snapshot.exception.parameters[i], 8);
	}
	put(exception + 160, context, 4);
	put(exception + 164, exceptionContext, 4);
	write(stream(Stream::Exception, sizeof(exception)), exception, sizeof(exception));

	if (!emergency) {
		auto modules = stream(Stream::Modules, uint32_t(4 + 108 * snapshot.modules.size()));
		put(listCount, snapshot.modules.size(), 4);
		write(modules, listCount, sizeof(listCount));
		modules += 4;
		for (const auto &module : snapshot.modules) {
			if (module.name.size() > (UINT32_MAX - 6) / 2 || module.codeView.size() > UINT32_MAX
					|| module.size > UINT64_MAX - module.base) {
				return false;
			}
			auto byteLength = uint32_t(module.name.size() * 2);
			auto nameOffset = reserve(uint64_t(byteLength) + 6);
			put(listCount, byteLength, 4);
			write(nameOffset, listCount, sizeof(listCount));
			uint32_t position = nameOffset + 4;
			uint8_t character[2];
			for (auto value : module.name) {
				put(character, value, 2);
				write(position, character, sizeof(character));
				position += 2;
			}
			put(character, 0, 2);
			write(position, character, sizeof(character));

			uint8_t entry[108] = {};
			put(entry, module.base, 8);
			put(entry + 8, module.size, 4);
			put(entry + 16, module.timestamp, 4);
			put(entry + 20, nameOffset, 4);
			put(entry + 76, module.codeView.size(), 4);
			put(entry + 80, append(module.codeView.data(), module.codeView.size()), 4);
			write(modules, entry, sizeof(entry));
			modules += sizeof(entry);
		}
	}

	uint8_t comment[32 + MaxCoverageReason] = {};
	size_t length = 0;
	for (auto c : MinidumpComment) { comment[length++] = uint8_t(c); }
	for (auto c : name) { comment[length++] = uint8_t(c); }
	if (!reason.empty()) {
		comment[length++] = ' ';
		for (auto c : reason) { comment[length++] = uint8_t(c); }
	}
	write(stream(Stream::Comment, uint32_t(length + 1)), comment, length + 1);

	if (wide) {
		auto info = stream(Stream::MemoryInfo, uint32_t(16 + 48 * snapshot.regions.size()));
		uint8_t infoHeader[16] = {};
		put(infoHeader, 16, 4);
		put(infoHeader + 4, 48, 4);
		put(infoHeader + 8, snapshot.regions.size(), 8);
		write(info, infoHeader, sizeof(infoHeader));
		info += sizeof(infoHeader);
		uint64_t end = 0;
		for (const auto &region : snapshot.regions) {
			if (!region.range.size || region.range.address < end
					|| region.range.size > UINT64_MAX - region.range.address) {
				return false;
			}
			end = region.range.address + region.range.size;
			uint8_t entry[48] = {};
			put(entry, region.range.address, 8);
			put(entry + 8, snapshot.platform == Platform::Windows ? region.allocationBase
					: region.range.address, 8);
			put(entry + 16, snapshot.platform == Platform::Windows ? region.allocationProtection
					: region.protection, 4);
			put(entry + 24, region.range.size, 8);
			put(entry + 32, region.state, 4);
			put(entry + 36, region.protection, 4);
			put(entry + 40, region.type, 4);
			write(info, entry, sizeof(entry));
			info += sizeof(entry);
		}

		const auto rangesCount = measure ? rangeCapacity : snapshot.memory.size();
		if (rangesCount > (UINT32_MAX - 16) / 16) {
			return false;
		}
		auto ranges = stream(Stream::Memory64, uint32_t(16 + 16 * rangesCount));
		auto payload = storedPayload ? storedPayload : next;
		if (payload < next) {
			return false;
		}
		uint8_t entry[16] = {};
		put(entry, snapshot.memory.size(), 8);
		put(entry + 8, payload, 8);
		write(ranges, entry, sizeof(entry));
		ranges += sizeof(entry);
		for (const auto &range : snapshot.memory) {
			if (range.size > UINT64_MAX - payload) {
				return false;
			}
			put(entry, range.address, 8);
			put(entry + 8, range.size, 8);
			write(ranges, entry, sizeof(entry));
			ranges += sizeof(entry);
			if (!storedPayload) {
				copyMemory(payload, range);
			}
			payload += range.size;
		}
	}

	uint8_t header[32] = {};
	put(header, MinidumpSignature, 4);
	put(header + 4, MinidumpVersion, 4);
	put(header + 8, count, 4);
	put(header + 12, 32, 4);
	put(header + 20, snapshot.timestamp, 4);
	put(header + 24,
			(wide ? MinidumpFullMemoryInfo : 0)
					| (snapshot.coverage == Coverage::Full ? MinidumpFullMemory : 0),
			8);
	return write(0, header, sizeof(header));
}

} // namespace

bool writeMinidump(const Snapshot &snapshot, SnapshotMemory memory, DumpOutput output) {
	return Writer{snapshot, memory, output}.run();
}

uint64_t measureMinidumpPrefix(const Snapshot &snapshot, uint32_t rangeCapacity) {
	Writer writer{snapshot, {}, {}};
	writer.measure = true;
	writer.rangeCapacity = rangeCapacity;
	return writer.run() ? writer.next : 0;
}

bool finishMinidump(const Snapshot &snapshot, SnapshotMemory stacks, DumpOutput output,
		uint64_t payloadOffset) {
	if (!payloadOffset
			|| (snapshot.coverage != Coverage::Full
					&& (snapshot.coverage != Coverage::Partial || snapshot.regions.empty()))) {
		return false;
	}
	Writer writer{snapshot, stacks, output};
	writer.storedPayload = payloadOffset;
	return writer.run();
}

} // namespace sprt::crash
