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

#include "SPCommon.h"
#include "SPMinidump.h"
#include <sprt/cxx/algorithm>

namespace STAPPLER_VERSIONIZED stappler::crash {

using namespace sprt::crash;

namespace {

constexpr uint32_t MaxEntries = 262'144;
constexpr uint32_t MaxModulePayload = 64 * 1'024 * 1'024;

uint64_t get(const uint8_t *src, size_t size) {
	uint64_t value = 0;
	for (size_t i = 0; i < size; ++i) { value |= uint64_t(src[i]) << (8 * i); }
	return value;
}

constexpr size_t slot(Stream stream) { return size_t(stream); }

bool validRange(MemoryRange range) { return range.size <= UINT64_MAX - range.address; }

} // namespace

bool Minidump::open(DumpInput input) {
	Minidump result;
	result._input = input;
	if (!result.parse()) {
		return false;
	}
	*this = sprt::move(result);
	return true;
}

bool Minidump::valid(Location loc) const {
	return loc.offset <= _input.size && loc.size <= _input.size - loc.offset;
}

bool Minidump::validPayload(Location loc) const {
	return valid(loc)
			&& (!loc.size
					|| (loc.offset >= 32
							&& (loc.offset >= _directory.offset + _directory.size
									|| loc.offset + loc.size <= _directory.offset)));
}

bool Minidump::read(Location loc, uint8_t *dst) const {
	return valid(loc) && loc.size <= SIZE_MAX
			&& (!loc.size || _input.read(_input.data, loc.offset, dst, size_t(loc.size)));
}

bool Minidump::parse() {
	uint8_t header[32];
	if (!_input.read || !read({0, sizeof(header)}, header) || get(header, 4) != MinidumpSignature
			|| get(header + 4, 2) != MinidumpVersion) {
		return false;
	}
	const auto count = get(header + 8, 4);
	const auto directory = get(header + 12, 4);
	if (count > 4'096 || directory < sizeof(header) || !valid({directory, count * 12})) {
		return false;
	}

	_directory = {directory, count * 12};
	Location streams[slot(Stream::MemoryInfo) + 1] = {};
	for (uint64_t i = 0; i < count; ++i) {
		uint8_t entry[12];
		if (!read({directory + i * 12, sizeof(entry)}, entry)) {
			return false;
		}
		auto type = get(entry, 4);
		Location loc{get(entry + 8, 4), get(entry + 4, 4)};
		if (!validPayload(loc)) {
			return false;
		}
		switch (static_cast<Stream>(type)) {
		case Stream::Threads:
		case Stream::Modules:
		case Stream::Memory:
		case Stream::Exception:
		case Stream::System:
		case Stream::Memory64:
		case Stream::Comment:
		case Stream::MemoryInfo:
			if (streams[type].size || !loc.size) {
				return false;
			}
			for (auto prev : streams) {
				if (prev.size && loc.offset < prev.offset + prev.size
						&& prev.offset < loc.offset + loc.size) {
					return false;
				}
			}
			streams[type] = loc;
			break;
		default: break;
		}
	}

	auto system = streams[slot(Stream::System)];
	uint8_t info[56];
	if (system.size < sizeof(info) || !read({system.offset, sizeof(info)}, info)) {
		return false;
	}
	_architecture = static_cast<Architecture>(get(info, 2));
	_platform = static_cast<Platform>(get(info + 20, 4));
	if (!contextSize(_architecture)) {
		return false;
	}

	const auto comment = streams[slot(Stream::Comment)];
	char buffer[32 + MaxCoverageReason] = {};
	if (comment.size && comment.size < sizeof(buffer)) {
		if (!read(comment, reinterpret_cast<uint8_t *>(buffer))) {
			return false;
		}
		StringView value(buffer);
		if (value.starts_with(MinidumpComment)) {
			value += MinidumpComment.size();
			auto separator = value.find(' ');
			auto state = value.sub(0, separator);
			if (state == "mini") {
				_coverage = Coverage::Mini;
			} else if (state == "full") {
				_coverage = Coverage::Full;
			} else if (state == "partial") {
				_coverage = Coverage::Partial;
			} else if (state == "emergency") {
				_coverage = Coverage::Emergency;
			}
			if (separator < value.size()
					&& (_coverage == Coverage::Partial || _coverage == Coverage::Emergency)) {
				auto reason = value.sub(separator + 1);
				if (reason.size() > MaxCoverageReason) {
					return false;
				}
				for (auto c : reason) {
					if (c < ' ' || c > '~') {
						return false;
					}
				}
				_coverageReason.assign(reason.data(), reason.size());
			}
		}
	}
	if (_coverage == Coverage::Full
			&& (!(get(header + 24, 8) & MinidumpFullMemory) || !streams[slot(Stream::Memory64)].size
					|| !streams[slot(Stream::MemoryInfo)].size)) {
		return false;
	}

	// Microsoft full dumps describe thread stacks with a zero RVA and store their bytes
	// in Memory64ListStream.
	const bool stacksInWideMemory = _platform == Platform::Windows
			&& (get(header + 24, 8) & MinidumpFullMemory)
			&& streams[slot(Stream::Memory64)].size;
	return parseThreads(streams[slot(Stream::Threads)], stacksInWideMemory)
			&& parseModules(streams[slot(Stream::Modules)])
			&& parseException(streams[slot(Stream::Exception)])
			&& parseMemory(streams[slot(Stream::Memory)], false)
			&& parseMemory(streams[slot(Stream::Memory64)], true)
			&& parseRegions(streams[slot(Stream::MemoryInfo)]);
}

bool Minidump::readRegisters(Location context, Registers &regs) const {
	uint8_t data[272];
	const auto size = _architecture == Architecture::X86_64 ? 256 : sizeof(data);
	if (context.size < size || !validPayload(context) || !read({context.offset, size}, data)) {
		return false;
	}
	if (_architecture == Architecture::X86_64) {
		if ((get(data + 48, 4) & 0x0010'0001) != 0x0010'0001) {
			return false;
		}
		regs.sp = get(data + 152, 8);
		regs.pc = get(data + 248, 8);
		regs.codeSegment = uint16_t(get(data + 56, 2));
		regs.stackSegment = uint16_t(get(data + 66, 2));
		regs.flags = uint32_t(get(data + 68, 4));
		for (size_t i = 0; i < 16; ++i) { regs.integer[i] = get(data + 120 + i * 8, 8); }
	} else {
		if ((get(data, 4) & 0x0040'0001) != 0x0040'0001) {
			return false;
		}
		regs.sp = get(data + 256, 8);
		regs.pc = get(data + 264, 8);
		regs.flags = uint32_t(get(data + 4, 4));
		for (size_t i = 0; i < 31; ++i) { regs.integer[i] = get(data + 8 + i * 8, 8); }
	}
	return true;
}

bool Minidump::parseThreads(Location loc, bool stacksInWideMemory) {
	uint8_t count[4];
	if (loc.size < sizeof(count) || !read({loc.offset, sizeof(count)}, count)) {
		return false;
	}
	auto n = get(count, 4);
	if (!n || n > MaxEntries || n * 48 > loc.size - sizeof(count)) {
		return false;
	}
	mem_std::Vector<uint32_t> ids;
	ids.reserve(n);
	for (uint64_t i = 0; i < n; ++i) {
		uint8_t entry[48];
		if (!read({loc.offset + 4 + i * sizeof(entry), sizeof(entry)}, entry)) {
			return false;
		}
		Thread thread;
		thread.id = uint32_t(get(entry, 4));
		thread.stack = {get(entry + 24, 8), get(entry + 32, 4)};
		auto stackOffset = get(entry + 36, 4);
		if (!validRange(thread.stack)
				|| ((!stacksInWideMemory || stackOffset)
						&& !validPayload({stackOffset, thread.stack.size}))
				|| !readRegisters({get(entry + 44, 4), get(entry + 40, 4)}, thread.registers)) {
			return false;
		}
		ids.emplace_back(thread.id);
		_threads.emplace_back(thread);
		if (thread.stack.size && stackOffset) {
			_memory.emplace_back(StoredRange{thread.stack, stackOffset});
		}
	}
	sprt::sort(ids.begin(), ids.end());
	for (size_t i = 1; i < ids.size(); ++i) {
		if (ids[i] == ids[i - 1]) {
			return false;
		}
	}
	return true;
}

bool Minidump::parseModules(Location loc) {
	if (!loc.size) {
		return true;
	}
	uint8_t count[4];
	if (loc.size < sizeof(count) || !read({loc.offset, sizeof(count)}, count)) {
		return false;
	}
	auto n = get(count, 4);
	if (n > MaxEntries || n * 108 > loc.size - sizeof(count)) {
		return false;
	}
	uint64_t budget = MaxModulePayload;
	for (uint64_t i = 0; i < n; ++i) {
		uint8_t entry[108];
		if (!read({loc.offset + 4 + i * sizeof(entry), sizeof(entry)}, entry)) {
			return false;
		}
		ModuleInfo module;
		module.base = get(entry, 8);
		module.size = uint32_t(get(entry + 8, 4));
		auto name = get(entry + 20, 4);
		uint8_t length[4];
		Location codeView{get(entry + 80, 4), get(entry + 76, 4)};
		if (!validRange({module.base, module.size}) || !validPayload({name, sizeof(length)})
				|| !read({name, sizeof(length)}, length) || !validPayload(codeView)) {
			return false;
		}
		auto bytes = get(length, 4);
		if (bytes % 2 || bytes + codeView.size > budget || !validPayload({name + 4, bytes})) {
			return false;
		}
		budget -= bytes + codeView.size;
		mem_std::Vector<uint8_t> text(bytes);
		module.codeView.resize(codeView.size);
		if (!read({name + 4, bytes}, text.data()) || !read(codeView, module.codeView.data())) {
			return false;
		}
		for (size_t j = 0; j < text.size(); j += 2) {
			module.name.emplace_back(char16_t(get(text.data() + j, 2)));
		}
		_modules.emplace_back(sprt::move(module));
	}
	return true;
}

bool Minidump::parseException(Location loc) {
	if (!loc.size) {
		return _coverage == Coverage::Unknown;
	}
	uint8_t data[168];
	if (loc.size < sizeof(data) || !read({loc.offset, sizeof(data)}, data)) {
		return false;
	}
	_exception.threadId = uint32_t(get(data, 4));
	_exception.code = uint32_t(get(data + 8, 4));
	_exception.flags = uint32_t(get(data + 12, 4));
	_exception.instruction = get(data + 24, 8);
	auto n = get(data + 32, 4);
	if (n > 15 || !readRegisters({get(data + 164, 4), get(data + 160, 4)}, _exception.registers)) {
		return false;
	}
	for (size_t i = 0; i < n; ++i) {
		_exception.parameters.emplace_back(get(data + 40 + i * 8, 8));
	}
	for (const auto &thread : _threads) {
		if (thread.id == _exception.threadId) {
			return true;
		}
	}
	return false;
}

bool Minidump::parseMemory(Location loc, bool wide) {
	if (!loc.size) {
		return true;
	}
	const size_t size = wide ? 16 : 4;
	uint8_t header[16];
	if (loc.size < size || !read({loc.offset, size}, header)) {
		return false;
	}
	auto n = get(header, wide ? 8 : 4);
	if (n > MaxEntries || n * 16 > loc.size - size) {
		return false;
	}
	auto base = wide ? get(header + 8, 8) : 0;
	if (wide && !valid({base, 0})) {
		return false;
	}
	auto &list = wide ? _wideMemory : _memory;
	for (uint64_t i = 0; i < n; ++i) {
		uint8_t entry[16];
		if (!read({loc.offset + size + i * sizeof(entry), sizeof(entry)}, entry)) {
			return false;
		}
		StoredRange range{{get(entry, 8), get(entry + 8, wide ? 8 : 4)},
			wide ? base : get(entry + 12, 4)};
		if (!validRange(range.range) || !validPayload({range.offset, range.range.size})) {
			return false;
		}
		if (range.range.size) {
			list.emplace_back(range);
		}
		if (wide) {
			base += range.range.size;
		}
	}
	if (wide) {
		sprt::sort(list.begin(), list.end(), [](const StoredRange &a, const StoredRange &b) {
			return a.range.address < b.range.address;
		});
		for (size_t i = 1; i < list.size(); ++i) {
			if (list[i - 1].range.address + list[i - 1].range.size > list[i].range.address) {
				return false;
			}
		}
	}

	return true;
}

bool Minidump::parseRegions(Location loc) {
	if (!loc.size) {
		return true;
	}
	uint8_t header[16];
	if (loc.size < sizeof(header) || !read({loc.offset, sizeof(header)}, header)) {
		return false;
	}
	auto prefix = get(header, 4);
	auto stride = get(header + 4, 4);
	auto count = get(header + 8, 8);
	if (prefix < sizeof(header) || prefix > loc.size || stride < 48 || count > MaxEntries
			|| count > (loc.size - prefix) / stride) {
		return false;
	}
	for (uint64_t i = 0; i < count; ++i) {
		uint8_t entry[48];
		if (!read({loc.offset + prefix + i * stride, sizeof(entry)}, entry)) {
			return false;
		}
		MemoryRegion region{{get(entry, 8), get(entry + 24, 8)}, uint32_t(get(entry + 36, 4)),
			uint32_t(get(entry + 32, 4)), uint32_t(get(entry + 40, 4)), get(entry + 8, 8),
			uint32_t(get(entry + 16, 4))};
		if (!validRange(region.range)) {
			return false;
		}
		_regions.emplace_back(region);
	}
	return true;
}

mem_std::Vector<MemoryRange> Minidump::getMemoryRanges() const {
	mem_std::Vector<MemoryRange> result;
	for (const auto *list : {&_wideMemory, &_memory}) {
		for (const auto &item : *list) { result.emplace_back(item.range); }
	}
	sprt::sort(result.begin(), result.end(),
			[](const MemoryRange &a, const MemoryRange &b) { return a.address < b.address; });
	size_t count = 0;
	for (auto item : result) {
		if (count && item.address <= result[count - 1].address + result[count - 1].size) {
			auto &previous = result[count - 1];
			previous.size = sprt::max(previous.size, item.address + item.size - previous.address);
		} else {
			result[count++] = item;
		}
	}
	result.resize(count);
	return result;
}

uint64_t Minidump::memoryAvailable(uint64_t address) const {
	for (const auto *list : {&_wideMemory, &_memory}) {
		for (const auto &item : *list) {
			if (address >= item.range.address && address - item.range.address < item.range.size) {
				return item.range.size - (address - item.range.address);
			}
		}
	}
	return 0;
}

bool Minidump::readMemory(uint64_t address, uint8_t *dst, size_t size) const {
	if (size > UINT64_MAX - address) {
		return false;
	}
	while (size) {
		const StoredRange *found = nullptr;
		for (const auto *ranges : {&_wideMemory, &_memory}) {
			for (const auto &range : *ranges) {
				if (address >= range.range.address
						&& address - range.range.address < range.range.size) {
					found = &range;
					break;
				}
			}
			if (found) {
				break;
			}
		}
		if (!found) {
			return false;
		}
		auto delta = address - found->range.address;
		auto available = found->range.size - delta;
		auto chunk = size_t(available < size ? available : size);
		if (!read({found->offset + delta, chunk}, dst)) {
			return false;
		}
		address += chunk;
		dst += chunk;
		size -= chunk;
	}
	return true;
}

} // namespace stappler::crash
