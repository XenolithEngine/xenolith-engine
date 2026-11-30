// SPDX-License-Identifier: MIT

#include "SPMinidump.h"
#include <sprt/c/__sprt_stdio.h>
#include <sprt/runtime/unicode.h>

namespace STAPPLER_VERSIONIZED stappler::crash {
namespace {

using Text = mem_std::String;
template <class T>
using Vector = mem_std::Vector<T>;

uint32_t little(const uint8_t *bytes, size_t size) {
	uint32_t value = 0;
	for (size_t i = 0; i < size; ++i) { value |= uint32_t(bytes[i]) << (i * 8); }
	return value;
}

bool load(const Text &path, Vector<uint8_t> &bytes, uint64_t limit) {
	auto file = __sprt_fopen(path.c_str(), "rb");
	if (!file) {
		return false;
	}
	auto length = __sprt_fseeko(file, 0, 2) == 0 ? __sprt_ftello(file) : -1;
	bool ok = length > 0 && uint64_t(length) <= limit && __sprt_fseeko(file, 0, 0) == 0;
	if (ok) {
		bytes.resize(length);
		ok = __sprt_fread(bytes.data(), 1, length, file) == size_t(length);
	}
	__sprt_fclose(file);
	if (!ok) {
		bytes.clear();
	}
	return ok;
}

bool identity(const uint8_t *record, const ModuleInfo &module) {
	return module.codeView.size() >= 24
			&& __builtin_memcmp(record, module.codeView.data() + 4, 20) == 0;
}

struct Procedure {
	uint32_t begin;
	uint32_t end;
	uint32_t unwind;
};

struct Section {
	uint32_t rva;
	uint32_t offset;
	uint32_t size;
};

struct Image {
	bool tried = false;
	bool valid = false;
	Vector<uint8_t> bytes;
	Vector<uint8_t> index;
	Vector<Section> sections;
	Vector<Procedure> procedures;

	const uint8_t *at(size_t offset, size_t size) const {
		return offset <= bytes.size() && size <= bytes.size() - offset ? bytes.data() + offset
																	   : nullptr;
	}

	const uint8_t *rva(uint32_t address, size_t size) const {
		for (const auto &section : sections) {
			if (address >= section.rva) {
				auto delta = address - section.rva;
				if (delta <= section.size && size <= section.size - delta) {
					return at(uint64_t(section.offset) + delta, size);
				}
			}
		}
		return nullptr;
	}
};

void openPe(Image &image, const ModuleInfo &module, StringView root, uint64_t &budget) {
	image.tried = true;
	if (root.empty() || module.codeView.size() < 24
			|| __builtin_memcmp(module.codeView.data(), "RSDS", 4) != 0) {
		return;
	}
	Text path(root.data(), root.size());
	path.append("/.pe/");
	for (size_t i = 4; i < 24; ++i) {
		auto byte = module.codeView[i];
		path.push_back("0123456789abcdef"[byte >> 4]);
		path.push_back("0123456789abcdef"[byte & 15]);
	}
	if (!load(path + "/image.pe", image.bytes, 256 * 1'024 * 1'024)) {
		return;
	}
	auto dos = image.at(0, 64);
	if (!dos || little(dos, 2) != 0x5a4d) {
		return;
	}
	auto peOffset = little(dos + 60, 4);
	auto pe = image.at(peOffset, 24);
	if (!pe || little(pe, 4) != 0x4550 || little(pe + 4, 2) != 0x8664) {
		return;
	}
	auto optionalSize = little(pe + 20, 2);
	auto optionalOffset = uint64_t(peOffset) + 24;
	auto optional = image.at(optionalOffset, optionalSize);
	if (!optional || optionalSize < 168 || little(optional, 2) != 0x20b
			|| little(optional + 108, 4) <= 6) {
		return;
	}
	auto sectionCount = little(pe + 6, 2);
	if (sectionCount > 96) {
		return;
	}
	for (uint32_t i = 0; i < sectionCount; ++i) {
		auto section = image.at(optionalOffset + optionalSize + 40 * i, 40);
		if (!section) {
			return;
		}
		image.sections.push_back(
				{little(section + 12, 4), little(section + 20, 4), little(section + 16, 4)});
	}
	auto debugSize = little(optional + 164, 4);
	auto debug = image.rva(little(optional + 160, 4), debugSize);
	bool matches = false;
	if (debug && debugSize <= 64 * 28) {
		for (size_t i = 0; i + 28 <= debugSize; i += 28) {
			auto entry = debug + i;
			auto record = image.at(little(entry + 24, 4), 24);
			if (little(entry + 12, 4) == 2 && little(entry + 16, 4) >= 24 && record
					&& __builtin_memcmp(record, "RSDS", 4) == 0 && identity(record + 4, module)) {
				matches = true;
				break;
			}
		}
	}
	if (!matches) {
		return;
	}

	auto tableSize = little(optional + 140, 4);
	auto table = image.rva(little(optional + 136, 4), tableSize);
	if (tableSize && (!table || tableSize % 12 || tableSize / 12 > 1'000'000)) {
		return;
	}
	for (uint32_t i = 0; i < tableSize; i += 12) {
		Procedure proc{little(table + i, 4), little(table + i + 4, 4), little(table + i + 8, 4)};
		if (proc.begin >= proc.end
				|| (!image.procedures.empty() && image.procedures.back().end > proc.begin)) {
			return;
		}
		image.procedures.push_back(proc);
	}
	image.valid = true;
	if (load(path + "/symbols.idx", image.index, 128 * 1'024 * 1'024)) {
		auto &idx = image.index;
		if (idx.size() < 32 || __builtin_memcmp(idx.data(), "SPPI", 4) != 0
				|| little(idx.data() + 4, 2) != 1 || little(idx.data() + 6, 2) != 0x8664
				|| !identity(idx.data() + 8, module)) {
			idx.clear();
		}
	}
}

void lookup(const Image &image, uint32_t rva, StackFrame &frame) {
	const auto &index = image.index;
	if (index.empty()) {
		return;
	}
	StringView name, source;
	uint32_t functionSpan = UINT32_MAX, lineSpan = UINT32_MAX, line = 0;
	auto count = little(index.data() + 28, 4);
	size_t offset = 32;
	if (count > (index.size() - offset) / 16) {
		return;
	}
	for (uint32_t i = 0; i < count; ++i) {
		if (index.size() - offset < 16) {
			return;
		}
		auto row = index.data() + offset;
		auto begin = little(row, 4), end = little(row + 4, 4);
		auto number = little(row + 8, 4), length = little(row + 12, 4);
		offset += 16;
		if (length > index.size() - offset || end <= begin) {
			return;
		}
		if (begin <= rva && rva < end) {
			StringView value(reinterpret_cast<const char *>(index.data() + offset), length);
			if (!number && end - begin < functionSpan) {
				functionSpan = end - begin;
				name = value;
			} else if (number && end - begin < lineSpan) {
				lineSpan = end - begin;
				source = value;
				line = number;
			}
		}
		offset += length;
	}
	if (offset == index.size()) {
		if (!name.empty()) {
			frame.function.assign(name.data(), name.size());
		}
		if (!source.empty()) {
			frame.source.assign(source.data(), source.size());
			frame.line = line;
		}
	}
}

struct Current {
	uint64_t pc;
	uint64_t regs[16];
};

bool word(const Minidump &dump, uint64_t offset, uint64_t &result) {
	uint8_t bytes[8];
	if (!dump.readMemory(offset, bytes, sizeof(bytes))) {
		return false;
	}
	result = little(bytes, 4) | (uint64_t(little(bytes + 4, 4)) << 32);
	return true;
}

bool pop(const Minidump &dump, Current &state, uint64_t &value) {
	auto &sp = state.regs[4];
	if (sp > UINT64_MAX - 8 || !word(dump, sp, value)) {
		return false;
	}
	sp += 8;
	return true;
}

bool add(uint64_t &value, uint64_t amount) {
	if (amount > UINT64_MAX - value) {
		return false;
	}
	value += amount;
	return true;
}

bool epilogue(const Minidump &dump, const Image &image, const Procedure &proc, uint32_t pc,
		Current &state) {
	auto next = state;
	auto &sp = next.regs[4];
	auto bytes = image.rva(pc, proc.end - pc < 32 ? proc.end - pc : 32);
	if (!bytes) {
		return false;
	}
	auto limit = proc.end - pc < 32 ? proc.end - pc : 32;
	size_t i = 0;
	if (limit >= 4 && bytes[0] == 0x48 && bytes[2] == 0xc4
			&& (bytes[1] == 0x83 || (bytes[1] == 0x81 && limit >= 7))) {
		i = bytes[1] == 0x83 ? 4 : 7;
		if (!add(sp, little(bytes + 3, i - 3))) {
			return false;
		}
	} else if (limit >= 4 && (bytes[0] & 0xfe) == 0x48 && bytes[1] == 0x8d
			&& (bytes[2] & 0x38) == 0x20 && (bytes[2] & 7) != 4) {
		const auto mode = bytes[2] >> 6;
		i = mode == 1 ? 4 : mode == 2 && limit >= 7 ? 7 : 0;
		if (!i) {
			return false;
		}
		auto reg = (bytes[2] & 7) | ((bytes[0] & 1) << 3);
		int64_t offset =
				i == 4 ? int64_t(int8_t(bytes[3])) : int64_t(int32_t(little(bytes + 3, 4)));
		auto base = next.regs[reg];
		if ((offset < 0 && base < uint64_t(-offset))
				|| (offset >= 0 && uint64_t(offset) > UINT64_MAX - base)) {
			return false;
		}
		sp = base + uint64_t(offset);
	}
	while (i < limit) {
		auto opcode = bytes[i++];
		bool returns = opcode == 0xc3;
		if ((opcode == 0xeb && i < limit) || (opcode == 0xe9 && limit - i >= 4)) {
			const auto size = opcode == 0xeb ? 1 : 4;
			auto delta =
					size == 1 ? int64_t(int8_t(bytes[i])) : int64_t(int32_t(little(bytes + i, 4)));
			auto destination = int64_t(pc) + int64_t(i) + size + delta;
			returns = destination < proc.begin || destination >= proc.end;
		} else if (opcode == 0xff && i < limit && (bytes[i] & 0xf8) == 0x20) {
			auto rm = bytes[i] & 7;
			auto count = rm == 4 ? 2u : 1u;
			if (count <= limit - i) {
				if (rm == 5 || (rm == 4 && (bytes[i + 1] & 7) == 5)) {
					count += 4;
				}
				returns = count <= limit - i;
			}
		}
		if (returns) {
			if (!pop(dump, next, next.pc)) {
				return false;
			}
			state = next;
			return true;
		}
		unsigned extension = 0;
		if (opcode == 0x41 && i < limit) {
			extension = 8;
			opcode = bytes[i++];
		}
		if (opcode < 0x58 || opcode > 0x5f || (opcode == 0x5c && !extension)
				|| !pop(dump, next, next.regs[extension + opcode - 0x58])) {
			return false;
		}
	}
	return false;
}

bool unwind(const Minidump &dump, const Image &image, Procedure proc, uint32_t pc,
		uint32_t epiloguePc, Current &state) {
	auto &sp = state.regs[4];
	for (unsigned chain = 0; chain < 16; ++chain) {
		auto header = image.rva(proc.unwind, 4);
		if (!header || (header[0] & 7) != 1 || proc.unwind > UINT32_MAX - 520) {
			return false;
		}
		auto flags = header[0] >> 3;
		auto prologue = header[1];
		auto slots = header[2];
		auto frame = header[3] & 15;
		auto frameOffset = (header[3] >> 4) * 16u;
		auto ops = image.rva(proc.unwind + 4, ((slots + 1) & ~1u) * 2);
		if (!ops || flags > 4) {
			return false;
		}
		if (!chain && epiloguePc < proc.end && epiloguePc - proc.begin >= prologue
				&& epilogue(dump, image, proc, epiloguePc, state)) {
			return true;
		}
		for (unsigned i = 0; i < slots;) {
			unsigned location = ops[i * 2], op = ops[i * 2 + 1] & 15, reg = ops[i * 2 + 1] >> 4;
			unsigned extra = 0;
			switch (op) {
			case 0:
			case 2:
			case 3:
			case 10: break;
			case 1:
				if (reg > 1) {
					return false;
				}
				extra = reg + 1;
				break;
			case 4:
			case 8: extra = 1; break;
			case 5:
			case 9: extra = 2; break;
			default: return false;
			}
			if (i + extra >= slots) {
				return false;
			}
			auto data = extra ? little(ops + (i + 1) * 2, extra * 2) : 0;
			i += extra + 1;
			if (!chain && pc - proc.begin < location) {
				continue;
			}
			switch (op) {
			case 0:
				if (reg == 4 || !pop(dump, state, state.regs[reg])) {
					return false;
				}
				break;
			case 1:
			case 2:
				if (!add(sp, op == 2 ? (reg * 8u + 8) : reg ? data : uint64_t(data) * 8)) {
					return false;
				}
				break;
			case 3:
				if (!frame || frame == 4 || state.regs[frame] < frameOffset) {
					return false;
				}
				sp = state.regs[frame] - frameOffset;
				break;
			case 4:
			case 5: {
				auto offset = sp;
				if (reg == 4 || !add(offset, op == 4 ? uint64_t(data) * 8 : data)
						|| !word(dump, offset, state.regs[reg])) {
					return false;
				}
				break;
			}
			case 10: {
				auto offset = sp;
				return reg <= 1 && add(offset, reg * 8u) && word(dump, offset, state.pc)
						&& add(offset, 24) && word(dump, offset, sp);
			}
			default: break; // XMM saves do not affect the integer unwind state.
			}
		}
		if (!(flags & 4)) {
			return pop(dump, state, state.pc);
		}
		auto next = image.rva(proc.unwind + 4 + ((slots + 1) & ~1u) * 2, 12);
		if (!next) {
			return false;
		}
		proc = {little(next, 4), little(next + 4, 4), little(next + 8, 4)};
		if (proc.begin >= proc.end) {
			return false;
		}
	}
	return false;
}

Text moduleName(const ModuleInfo &module) {
	Text out;
	for (size_t i = 0; i < module.name.size();) {
		uint8_t consumed = 0;
		auto codepoint = sprt::unicode::utf16Decode32(module.name.data() + i,
				module.name.size() - i, consumed);
		sprt::unicode::utf8EncodeCb([&](char c) { out.push_back(c); }, codepoint);
		i += consumed ? consumed : 1;
	}
	return out;
}

} // namespace

StackTrace unwindWindows(const Minidump &dump, uint32_t tid, StringView symbolRoot) {
	StackTrace trace;
	if (dump.getPlatform() != Platform::Windows || dump.getArchitecture() != Architecture::X86_64) {
		trace.reason = "unsupported Windows architecture";
		return trace;
	}
	const Registers *regs = nullptr;
	for (const auto &thread : dump.getThreads()) {
		if (thread.id == tid) {
			regs = tid == dump.getException().threadId ? &dump.getException().registers
													   : &thread.registers;
			break;
		}
	}
	if (!regs) {
		trace.reason = "thread not found";
		return trace;
	}
	Current state{regs->pc, {}};
	__builtin_memcpy(state.regs, regs->integer, sizeof(state.regs));
	state.regs[4] = regs->sp;
	auto modules = dump.getModules();
	Vector<Image> images(modules.size());
	size_t opened = 0;
	uint64_t budget = 256 * 1'024 * 1'024;
	for (unsigned depth = 0; depth < 128 && state.pc; ++depth) {
		StackFrame frame;
		frame.pc = state.pc;
		frame.sp = state.regs[4];
		auto address = depth ? state.pc - 1 : state.pc;
		bool advanced = false;
		const char *reason = "module unavailable";
		for (size_t i = 0; i < modules.size(); ++i) {
			const auto &module = modules[i];
			if (address < module.base || address - module.base >= module.size) {
				continue;
			}
			frame.module = moduleName(module);
			frame.moduleOffset = address - module.base;
			auto &image = images[i];
			if (!image.tried && opened < 32) {
				++opened;
				openPe(image, module, symbolRoot, budget);
			}
			if (!image.valid) {
				reason = "matching PE image unavailable";
				break;
			}
			auto pc = uint32_t(frame.moduleOffset);
			lookup(image, pc, frame);
			const Procedure *proc = nullptr;
			size_t low = 0, high = image.procedures.size();
			while (low < high) {
				auto mid = low + (high - low) / 2;
				const auto &candidate = image.procedures[mid];
				if (pc < candidate.begin) {
					high = mid;
				} else if (pc >= candidate.end) {
					low = mid + 1;
				} else {
					proc = &candidate;
					break;
				}
			}
			auto actual = state.pc - module.base;
			advanced = proc ? unwind(dump, image, *proc, pc,
									  actual <= UINT32_MAX ? uint32_t(actual) : UINT32_MAX, state)
							: pop(dump, state, state.pc);
			reason = "unavailable stack memory or unsupported PE unwind";
			break;
		}
		auto sp = frame.sp;
		trace.frames.emplace_back(sprt::move(frame));
		if (!advanced || state.regs[4] <= sp) {
			trace.reason = advanced ? "non-increasing stack pointer" : reason;
			return trace;
		}
	}
	trace.reason = state.pc ? "frame limit reached" : "end of stack";
	return trace;
}

} // namespace stappler::crash
