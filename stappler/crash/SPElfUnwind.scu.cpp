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

#include "SPMinidump.h"
#include <sprt/c/__sprt_stdio.h>
#include <sprt/cxx/algorithm>
#include <sprt/runtime/unicode.h>

namespace STAPPLER_VERSIONIZED stappler::crash {
namespace {

using Text = mem_std::String;
template <typename T>
using Vector = mem_std::Vector<T>;
using Bytes = Vector<uint8_t>;

struct Cursor {
	const uint8_t *p = nullptr;
	size_t left = 0;
	bool ok = true;

	uint64_t word(unsigned count) {
		if (count > left || count > 8) {
			ok = false;
			return 0;
		}
		uint64_t value = 0;
		for (unsigned i = 0; i < count; ++i) { value |= uint64_t(p[i]) << (8 * i); }
		p += count;
		left -= count;
		return value;
	}

	uint64_t leb(bool sign = false) {
		uint64_t value = 0;
		for (unsigned shift = 0; shift < 70; shift += 7) {
			auto byte = word(1);
			auto bits = byte & 0x7f;
			if (!ok || (shift == 63 && bits > 1 && (!sign || bits != 0x7f))) {
				ok = false;
				return 0;
			}
			value |= bits << shift;
			if (!(byte & 0x80)) {
				if (sign && shift < 57 && (byte & 0x40)) {
					value |= UINT64_MAX << (shift + 7);
				}
				return value;
			}
		}
		ok = false;
		return 0;
	}

	Cursor take(uint64_t size) {
		if (!ok || size > left) {
			ok = false;
			return {nullptr, 0, false};
		}
		Cursor out{p, size_t(size)};
		if (size) {
			p += size;
		}
		left -= size;
		return out;
	}

	StringView string() {
		for (size_t size = 0; size < left; ++size) {
			if (!p[size]) {
				auto item = take(size + 1);
				return StringView(reinterpret_cast<const char *>(item.p), size);
			}
		}
		ok = false;
		return {};
	}
};

struct File {
	__sprt_FILE *handle = nullptr;
	uint64_t size = 0;
	explicit File(const Text &path) {
		handle = __sprt_fopen(path.c_str(), "rb");
		if (handle && __sprt_fseeko(handle, 0, 2) == 0) {
			auto length = __sprt_ftello(handle);
			if (length > 0) {
				size = uint64_t(length);
			}
		}
	}
	~File() {
		if (handle) {
			__sprt_fclose(handle);
		}
	}
	bool read(uint64_t offset, void *data, size_t length) {
		return handle && offset <= size && length <= size - offset
				&& __sprt_fseeko(handle, offset, 0) == 0
				&& __sprt_fread(data, 1, length, handle) == length;
	}
	Bytes bytes(uint64_t offset, uint64_t length) {
		if (!length || length > 128 * 1'024 * 1'024 || offset > size || length > size - offset) {
			return {};
		}
		Bytes result(length);
		if (!read(offset, result.data(), result.size())) {
			result.clear();
		}
		return result;
	}
};

struct Section {
	uint32_t name = 0;
	uint32_t type = 0;
	uint64_t address = 0;
	uint64_t offset = 0;
	uint64_t size = 0;
	uint32_t link = 0;
	uint64_t stride = 0;
};
struct Symbol {
	uint64_t start;
	uint64_t size;
	uint32_t name;
};

struct SymbolTable {
	Vector<Symbol> entries;
	Bytes strings;
};

struct Image {
	bool tried = false;
	bool present = false;
	uint64_t base = 0;
	uint64_t frameAddress = 0;
	Bytes frames;
	Bytes compact;
	Bytes lines;
	SymbolTable symbols;
};

bool matchingNotes(Cursor notes, SpanView<uint8_t> id) {
	while (notes.ok && notes.left >= 12) {
		auto nameSize = notes.word(4), dataSize = notes.word(4), type = notes.word(4);
		auto name = notes.take((nameSize + 3) & ~uint64_t(3));
		auto data = notes.take((dataSize + 3) & ~uint64_t(3));
		if (notes.ok && type == 3 && nameSize == 4 && dataSize == id.size()
				&& __builtin_memcmp(name.p, "GNU", 4) == 0
				&& __builtin_memcmp(data.p, id.data(), id.size()) == 0) {
			return true;
		}
	}
	return false;
}

void loadSymbols(File &file, const Section &section, const Vector<Section> &sections,
		SymbolTable &table) {
	if (section.stride != 24 || section.link >= sections.size() || section.size % 24
			|| section.size / 24 > 1'000'000) {
		return;
	}
	auto entries = file.bytes(section.offset, section.size);
	auto &strings = sections[section.link];
	auto names = file.bytes(strings.offset, strings.size);
	if (entries.empty() || names.empty()) {
		return;
	}

	Vector<Symbol> functions;
	Cursor tableBytes{entries.data(), entries.size()};
	while (tableBytes.left) {
		auto name = uint32_t(tableBytes.word(4));
		auto info = tableBytes.word(1);
		tableBytes.word(1);
		auto index = tableBytes.word(2);
		auto address = tableBytes.word(8);
		auto size = tableBytes.word(8);
		if ((info & 15) == 2 && index && name < names.size() && size <= UINT64_MAX - address) {
			functions.emplace_back(Symbol{address, size, name});
		}
	}
	if (functions.empty()) {
		return;
	}
	sprt::sort(functions.begin(), functions.end(), [](const Symbol &a, const Symbol &b) {
		return a.start != b.start ? a.start < b.start : a.size < b.size;
	});
	table.entries = sprt::move(functions);
	table.strings = sprt::move(names);
}

bool loadElf(File &file, Architecture arch, SpanView<uint8_t> id, Image &image, bool debug) {
	uint8_t header[64];
	if (!file.read(0, header, sizeof(header)) || __builtin_memcmp(header, "\177ELF\2\1\1", 7)) {
		return false;
	}
	Cursor h{header + 16, sizeof(header) - 16};
	auto type = h.word(2);
	if ((type != 2 && type != 3) || h.word(2) != (arch == Architecture::Arm64 ? 183 : 62)) {
		return false;
	}
	h.take(12);
	auto phoff = h.word(8), shoff = h.word(8);
	h.take(6);
	auto phstride = h.word(2), phnum = h.word(2);
	auto shstride = h.word(2), shnum = h.word(2), shnames = h.word(2);
	if (!h.ok || shstride != 64 || !shnum || shnames >= shnum || phnum > 1'024
			|| (!debug && phstride != 56)) {
		return false;
	}
	auto raw = file.bytes(shoff, shnum * shstride);
	if (raw.empty()) {
		return false;
	}
	Cursor sectionBytes{raw.data(), raw.size()};
	Vector<Section> sections;
	bool matched = false;
	for (size_t i = 0; i < shnum; ++i) {
		Section section;
		section.name = uint32_t(sectionBytes.word(4));
		section.type = uint32_t(sectionBytes.word(4));
		sectionBytes.take(8);
		section.address = sectionBytes.word(8);
		section.offset = sectionBytes.word(8);
		section.size = sectionBytes.word(8);
		section.link = uint32_t(sectionBytes.word(4));
		sectionBytes.take(12);
		section.stride = sectionBytes.word(8);
		if (section.type == 7 && section.size <= 64 * 1'024) {
			auto note = file.bytes(section.offset, section.size);
			matched |= matchingNotes({note.data(), note.size()}, id);
		}
		sections.emplace_back(section);
	}
	if (!matched) {
		return false;
	}

	if (!debug) {
		bool base = false;
		for (uint64_t i = 0; i < phnum; ++i) {
			uint8_t bytes[56];
			if (phoff > file.size || i * 56 > file.size - phoff
					|| !file.read(phoff + i * 56, bytes, sizeof(bytes))) {
				return false;
			}
			Cursor entry{bytes, sizeof(bytes)};
			auto kind = entry.word(4);
			entry.take(4);
			auto offset = entry.word(8), address = entry.word(8);
			if (kind == 1 && offset == 0 && !base) {
				image.base = address;
				base = true;
			}
		}
		if (!base) {
			return false;
		}
	}
	auto names = file.bytes(sections[shnames].offset, sections[shnames].size);
	const Section *symbolTable = nullptr;
	const Section *dynamic = nullptr;
	for (const auto &section : sections) {
		if (section.name >= names.size()) {
			continue;
		}
		Cursor c{names.data() + section.name, names.size() - section.name};
		auto name = c.string();
		if (!debug && name == ".eh_frame") {
			image.frames = file.bytes(section.offset, section.size);
			image.frameAddress = section.address;
		} else if (name == ".debug_line" && image.lines.empty()) {
			image.lines = file.bytes(section.offset, section.size);
		} else if (section.type == 2 && name == ".symtab") {
			symbolTable = &section;
		} else if (section.type == 11 && name == ".dynsym") {
			dynamic = &section;
		}
	}
	if (symbolTable || (dynamic && image.symbols.entries.empty())) {
		loadSymbols(file, *(symbolTable ? symbolTable : dynamic), sections, image.symbols);
	}
	return true;
}

bool loadImage(StringView root, const ModuleInfo &mod, Architecture arch, Image &image) {
	image.tried = true;
	const auto &cv = mod.codeView;
	if (root.empty() || cv.size() < 6 || cv.size() > 68 || __builtin_memcmp(cv.data(), "LEpB", 4)) {
		return false;
	}
	Text path(root.data(), root.size());
	path.append("/.build-id/");
	constexpr char Hex[] = "0123456789abcdef";
	for (size_t i = 4; i < cv.size(); ++i) {
		path.push_back(Hex[cv[i] >> 4]);
		path.push_back(Hex[cv[i] & 15]);
		if (i == 4) {
			path.push_back('/');
		}
	}
	auto id = SpanView<uint8_t>(cv.data() + 4, cv.size() - 4);
	File elf(path + ".elf");
	if (!loadElf(elf, arch, id, image, false)) {
		return false;
	}
	File debug(path + ".debug");
	loadElf(debug, arch, id, image, true);
	return image.present = true;
}

#include "SPMachOUnwind.cc"

StringView symbolAt(const Image &image, uint64_t pc) {
	const auto &entries = image.symbols.entries;
	auto it = sprt::upper_bound(entries.begin(), entries.end(), pc,
			[](uint64_t value, const Symbol &s) { return value < s.start; });
	if (it == entries.begin()) {
		return {};
	}
	--it;
	if ((!it->size && pc != it->start) || (it->size && pc - it->start >= it->size)) {
		return {};
	}
	auto &names = image.symbols.strings;
	return Cursor{names.data() + it->name, names.size() - it->name}.string();
}

struct SourceFile {
	StringView name;
	uint64_t directory;
};

void lineAt(const Image &image, uint64_t pc, StackFrame &frame) {
	Cursor all{image.lines.data(), image.lines.size()};
	while (all.ok && all.left >= 4) {
		auto size = all.word(4);
		if (!size || size == UINT32_MAX) {
			break;
		}
		auto unit = all.take(size);
		auto version = unit.word(2);
		if (version < 2 || version > 4) {
			continue;
		}
		auto headerSize = unit.word(4);
		auto header = unit.take(headerSize);
		auto minStep = header.word(1);
		auto ops = version >= 4 ? header.word(1) : 1;
		header.word(1);
		auto lineBase = int8_t(header.word(1));
		auto lineRange = header.word(1);
		auto opcodeBase = header.word(1);
		if (!header.ok || !minStep || ops != 1 || !lineRange || !opcodeBase) {
			continue;
		}
		auto lengths = header.take(opcodeBase - 1);
		Vector<StringView> dirs;
		Vector<SourceFile> files;
		while (header.ok && header.left) {
			auto path = header.string();
			if (path.empty()) {
				break;
			}
			dirs.emplace_back(path);
		}
		auto readName = [&](Cursor &cursor) {
			auto name = cursor.string();
			if (name.empty()) {
				return false;
			}
			auto dir = cursor.leb();
			cursor.leb();
			cursor.leb();
			if (!cursor.ok || files.size() >= 100'000) {
				return false;
			}
			files.emplace_back(SourceFile{name, dir});
			return true;
		};
		while (header.ok && header.left && readName(header)) { }
		if (!header.ok) {
			continue;
		}

		uint64_t address = 0, file = 1, previousAddress = 0, previousFile = 0;
		int64_t line = 1, previousLine = 0;
		bool haveRow = false;
		auto advance = [&](uint64_t delta) {
			if (delta > (UINT64_MAX - address) / minStep) {
				unit.ok = false;
				return;
			}
			address += delta * minStep;
		};
		auto addLine = [&](int64_t delta) {
			if (__builtin_add_overflow(line, delta, &line)) {
				unit.ok = false;
			}
		};
		while (unit.ok && unit.left) {
			auto opcode = unit.word(1);
			bool emit = false, end = false;
			if (!opcode) {
				auto length = unit.leb();
				auto extended = unit.take(length);
				auto kind = extended.word(1);
				if (kind == 1) {
					emit = true;
					end = true;
				} else if (kind == 2) {
					address = extended.word(8);
				} else if (kind == 3) {
					readName(extended);
				}
				if (!extended.ok) {
					unit.ok = false;
				}
			} else if (opcode >= opcodeBase) {
				auto adjusted = opcode - opcodeBase;
				advance(adjusted / lineRange);
				addLine(lineBase + int64_t(adjusted % lineRange));
				emit = true;
			} else {
				switch (opcode) {
				case 1: emit = true; break;
				case 2: advance(unit.leb()); break;
				case 3: addLine(int64_t(unit.leb(true))); break;
				case 4: file = unit.leb(); break;
				case 8: advance((255 - opcodeBase) / lineRange); break;
				case 9: {
					auto delta = unit.word(2);
					if (__builtin_add_overflow(address, delta, &address)) {
						unit.ok = false;
					}
					break;
				}
				default:
					if (!lengths.ok) {
						unit.ok = false;
						break;
					}
					for (unsigned count = lengths.p[opcode - 1]; count && unit.ok; --count) {
						unit.leb();
					}
					break;
				}
			}
			if (!emit || !unit.ok) {
				continue;
			}
			if (haveRow && pc >= previousAddress && pc < address && previousFile
					&& previousFile <= files.size() && previousLine > 0
					&& previousLine <= UINT32_MAX) {
				const auto &source = files[previousFile - 1];
				if (!source.name.starts_with("/") && source.directory
						&& source.directory <= dirs.size()) {
					auto dir = dirs[source.directory - 1];
					frame.source.assign(dir.data(), dir.size());
					frame.source.push_back('/');
				}
				frame.source.append(source.name.data(), source.name.size());
				frame.line = uint32_t(previousLine);
				return;
			}
			haveRow = !end;
			previousAddress = address;
			previousFile = file;
			previousLine = line;
			if (end) {
				address = 0;
				file = 1;
				line = 1;
			}
		}
	}
}

bool addSigned(uint64_t base, int64_t delta, uint64_t &value) {
	if (delta >= 0) {
		return !__builtin_add_overflow(base, uint64_t(delta), &value);
	}
	auto magnitude = uint64_t(0) - uint64_t(delta);
	if (base < magnitude) {
		return false;
	}
	value = base - magnitude;
	return true;
}

uint64_t encoded(Cursor &input, uint8_t format, uint64_t offset) {
	const auto kind = format & 15;
	uint64_t value = 0;
	switch (kind) {
	case 0:
	case 4:
	case 12: value = input.word(8); break;
	case 1: value = input.leb(); break;
	case 2: value = input.word(2); break;
	case 3: value = input.word(4); break;
	case 9: value = input.leb(true); break;
	case 10: value = uint64_t(int64_t(int16_t(input.word(2)))); break;
	case 11: value = uint64_t(int64_t(int32_t(input.word(4)))); break;
	default: input.ok = false; return 0;
	}
	switch (format & 0x70) {
	case 0: return value;
	case 0x10:
		if (!addSigned(offset, int64_t(value), value)) {
			input.ok = false;
		}
		return value;
	default: input.ok = false; return 0;
	}
}

struct Cie {
	uint64_t alignment = 0;
	int64_t dataAlignment = 0;
	uint64_t ra = 0;
	uint8_t pointer = 0;
	bool augmented = false;
	Cursor instructions;
};

Cursor cfiRecord(Cursor &cursor, unsigned &refSize) {
	auto length = cursor.word(4);
	refSize = 4;
	if (length == UINT32_MAX) {
		length = cursor.word(8);
		refSize = 8;
	}
	return cursor.take(length);
}

bool readCie(const Image &image, uint64_t offset, Cie &cie) {
	if (offset >= image.frames.size()) {
		return false;
	}
	Cursor record{image.frames.data() + offset, image.frames.size() - offset};
	unsigned refSize = 0;
	auto entry = cfiRecord(record, refSize);
	if (!entry.left || entry.word(refSize) != 0) {
		return false;
	}
	auto version = entry.word(1);
	auto augmentation = entry.string();
	if (version != 1 && version != 3 && version != 4) {
		return false;
	}
	if (version == 4 && (entry.word(1) != 8 || entry.word(1) != 0)) {
		return false;
	}
	cie.alignment = entry.leb();
	cie.dataAlignment = int64_t(entry.leb(true));
	cie.ra = version == 1 ? entry.word(1) : entry.leb();
	if (!augmentation.empty()) {
		if (augmentation.front() != 'z') {
			return false;
		}
		cie.augmented = true;
		auto aug = entry.take(entry.leb());
		for (size_t i = 1; i < augmentation.size() && aug.ok; ++i) {
			switch (augmentation[i]) {
			case 'R': cie.pointer = uint8_t(aug.word(1)); break;
			case 'L': aug.word(1); break;
			case 'P': {
				auto form = uint8_t(aug.word(1));
				auto displacement = uint64_t(aug.p - image.frames.data());
				uint64_t at = 0;
				if (__builtin_add_overflow(image.frameAddress, displacement, &at)) {
					return false;
				}
				encoded(aug, form, at);
				break;
			}
			case 'S': break;
			default: return false;
			}
		}
		if (!aug.ok) {
			return false;
		}
	}
	cie.instructions = entry;
	return entry.ok && cie.alignment && cie.ra < 33 && !(cie.pointer & 0x80);
}

enum class RuleKind : uint8_t {
	Same,
	Undefined,
	Offset,
	ValueOffset,
	Register,
	Expression
};
struct Rule {
	RuleKind kind = RuleKind::Same;
	int64_t argument = 0;
};
struct Cfi {
	Rule rule[33]{};
	uint64_t cfaReg = UINT64_MAX;
	int64_t cfaOffset = 0;
};

bool applyRules(Cursor code, const Cie &cie, const Cfi &initial, Cfi &state, uint64_t current,
		uint64_t target) {
	Cfi remembered[16];
	size_t depth = 0;
	auto set = [&](uint64_t reg, RuleKind kind, int64_t arg = 0) {
		if (reg < 33) {
			state.rule[reg] = {kind, arg};
		}
	};
	auto setScaled = [&](uint64_t reg, int64_t raw, RuleKind kind) {
		int64_t amount;
		if (__builtin_mul_overflow(raw, cie.dataAlignment, &amount)) {
			code.ok = false;
		} else {
			set(reg, kind, amount);
		}
	};
	auto advance = [&](uint64_t count) {
		uint64_t bytes = 0;
		if (__builtin_mul_overflow(count, cie.alignment, &bytes)
				|| __builtin_add_overflow(current, bytes, &current)) {
			code.ok = false;
		}
	};
	auto cfa = [&](uint64_t reg, uint64_t amount, bool scaled) {
		state.cfaReg = reg;
		if (scaled) {
			if (__builtin_mul_overflow(int64_t(amount), cie.dataAlignment, &state.cfaOffset)) {
				code.ok = false;
			}
		} else if (amount > INT64_MAX) {
			code.ok = false;
		} else {
			state.cfaOffset = int64_t(amount);
		}
	};
	while (code.ok && code.left && current <= target) {
		auto op = code.word(1);
		if (op >= 0x40) {
			auto arg = op & 63;
			if (op < 0x80) {
				advance(arg);
			} else if (op < 0xc0) {
				setScaled(arg, int64_t(code.leb()), RuleKind::Offset);
			} else if (arg < 33) {
				state.rule[arg] = initial.rule[arg];
			}
			continue;
		}
		switch (op) {
		case 0: break;
		case 1: {
			auto next = code.word(8);
			if (next < current) {
				return false;
			}
			current = next;
			break;
		}
		case 2:
		case 3:
		case 4: advance(code.word(op == 2 ? 1 : op == 3 ? 2 : 4)); break;
		case 5:
		case 17:
		case 20:
		case 21: {
			auto reg = code.leb(), offset = code.leb(op == 17 || op == 21);
			if ((op == 5 || op == 20) && offset > INT64_MAX) {
				return false;
			}
			setScaled(reg, int64_t(offset),
					op == 5 || op == 17 ? RuleKind::Offset : RuleKind::ValueOffset);
			break;
		}
		case 6: {
			auto reg = code.leb();
			if (reg < 33) {
				state.rule[reg] = initial.rule[reg];
			}
			break;
		}
		case 7:
		case 8: set(code.leb(), op == 7 ? RuleKind::Undefined : RuleKind::Same); break;
		case 9: {
			auto reg = code.leb();
			auto source = code.leb();
			if (source >= 33) {
				return false;
			}
			set(reg, RuleKind::Register, int64_t(source));
			break;
		}
		case 10:
			if (depth == 16) {
				return false;
			}
			remembered[depth++] = state;
			break;
		case 11:
			if (!depth) {
				return false;
			}
			state = remembered[--depth];
			break;
		case 12:
		case 18: {
			auto reg = code.leb(), amount = code.leb(op == 18);
			cfa(reg, amount, op == 18);
			break;
		}
		case 13: state.cfaReg = code.leb(); break;
		case 14:
		case 19: cfa(state.cfaReg, code.leb(op == 19), op == 19); break;
		case 15:
			state.cfaReg = UINT64_MAX;
			code.take(code.leb());
			break;
		case 16:
		case 22: {
			auto reg = code.leb();
			code.take(code.leb());
			set(reg, RuleKind::Expression);
			break;
		}
		case 0x2e: code.leb(); break; // DW_CFA_GNU_args_size
		default: return false;
		}
	}
	return code.ok;
}

bool rulesAt(const Image &image, uint64_t pc, Cfi &rules, uint64_t &returnRegister) {
	Cursor entries{image.frames.data(), image.frames.size()};
	while (entries.ok && entries.left >= 4) {
		unsigned refSize = 0;
		auto fde = cfiRecord(entries, refSize);
		if (!fde.left) {
			break;
		}
		auto reference = uint64_t(fde.p - image.frames.data());
		auto delta = fde.word(refSize);
		if (!delta || delta > reference) {
			continue;
		}
		Cie cie;
		if (!readCie(image, reference - delta, cie)) {
			continue;
		}
		uint64_t fieldAddress = 0;
		if (__builtin_add_overflow(image.frameAddress, uint64_t(fde.p - image.frames.data()),
					&fieldAddress)) {
			continue;
		}
		auto begin = encoded(fde, cie.pointer, fieldAddress);
		auto length = encoded(fde, cie.pointer & 15, 0);
		if (!fde.ok || pc < begin || pc - begin >= length) {
			continue;
		}
		if (cie.augmented) {
			fde.take(fde.leb());
		}
		Cfi defaults;
		Cfi initial;
		if (!applyRules(cie.instructions, cie, defaults, initial, 0, UINT64_MAX)) {
			return false;
		}
		rules = initial;
		returnRegister = cie.ra;
		return applyRules(fde, cie, initial, rules, begin, pc);
	}
	return false;
}

struct RegistersAt {
	uint64_t values[33]{};
	uint64_t mask = 0;
	unsigned sp;
	unsigned fp;
	unsigned ip;
	bool has(unsigned index) const { return index < 33 && (mask & (uint64_t(1) << index)); }
	void set(unsigned index, uint64_t value) {
		values[index] = value;
		mask |= uint64_t(1) << index;
	}
};

RegistersAt fromDump(Architecture arch, const Registers &input) {
	if (arch == Architecture::Arm64) {
		RegistersAt result{{}, 0, 31, 29, 32};
		for (unsigned i = 0; i < 31; ++i) { result.set(i, input.integer[i]); }
		result.set(result.sp, input.sp);
		result.set(result.ip, input.pc);
		return result;
	}
	RegistersAt result{{}, 0, 7, 6, 16};
	const unsigned order[] = {0, 2, 1, 3, 6, 7, 5, 4, 8, 9, 10, 11, 12, 13, 14, 15};
	for (unsigned i = 0; i < 16; ++i) { result.set(i, input.integer[order[i]]); }
	result.set(result.sp, input.sp);
	result.set(result.ip, input.pc);
	return result;
}

bool readWord(const Minidump &dump, uint64_t address, uint64_t &value) {
	uint8_t bytes[8];
	if (!dump.readMemory(address, bytes, sizeof(bytes))) {
		return false;
	}
	value = Cursor{bytes, sizeof(bytes)}.word(8);
	return true;
}

bool unwindCfi(const Minidump &dump, const Image &image, uint64_t relative, RegistersAt &regs) {
	Cfi rules;
	uint64_t index = 0, cfa = 0;
	if (!rulesAt(image, relative, rules, index) || rules.cfaReg >= 33
			|| !regs.has(unsigned(rules.cfaReg))
			|| !addSigned(regs.values[rules.cfaReg], rules.cfaOffset, cfa)
			|| cfa < regs.values[regs.sp]) {
		return false;
	}
	RegistersAt next{{}, 0, regs.sp, regs.fp, regs.ip};
	for (unsigned i = 0; i < 33; ++i) {
		const auto &rule = rules.rule[i];
		uint64_t value = 0;
		bool valid = false;
		switch (rule.kind) {
		case RuleKind::Same:
			valid = regs.has(i);
			value = regs.values[i];
			break;
		case RuleKind::Register:
			valid = regs.has(unsigned(rule.argument));
			value = regs.values[rule.argument];
			break;
		case RuleKind::Offset:
			valid = addSigned(cfa, rule.argument, value) && readWord(dump, value, value);
			break;
		case RuleKind::ValueOffset: valid = addSigned(cfa, rule.argument, value); break;
		default: break;
		}
		if (valid) {
			next.set(i, value);
		}
	}
	if (!next.has(unsigned(index))) {
		return false;
	}
	next.set(next.sp, cfa);
	next.set(next.ip, next.values[index]);
	if (next.ip == 32) {
		// AArch64: the recovered LR is the current return address. The next LR
		// value is only known after applying that frame's CFI.
		next.mask &= ~(uint64_t(1) << 30);
	}
	if (cfa == regs.values[regs.sp] && next.values[next.ip] == regs.values[regs.ip]) {
		return false;
	}
	regs = next;
	return true;
}

bool unwindFramePointer(const Minidump &dump, RegistersAt &regs) {
	if (!regs.has(regs.fp)) {
		return false;
	}
	uint64_t next = 0, pc = 0;
	auto pointer = regs.values[regs.fp];
	if (pointer < regs.values[regs.sp] || pointer % 8 || pointer > UINT64_MAX - 16
			|| !readWord(dump, pointer, next) || !readWord(dump, pointer + 8, pc)
			|| (next && (next <= pointer || next % 8))) {
		return false;
	}
	regs.mask = 0;
	regs.set(regs.fp, next);
	regs.set(regs.ip, pc);
	regs.set(regs.sp, pointer + 16);
	return true;
}

uint32_t compactEncoding(const Image &image, uint64_t offset) {
	const auto bytes = SpanView<uint8_t>(image.compact.data(), image.compact.size());
	auto at = [&](uint64_t position) { return machCursor(bytes, position); };
	auto header = at(0);
	if (header.word(4) != 1) {
		return 0;
	}
	auto commonOffset = header.word(4), commonCount = header.word(4);
	header.word(8); // Personality table
	auto indexOffset = header.word(4), indexCount = header.word(4);
	if (!header.ok || indexCount < 2 || indexOffset > bytes.size()
			|| indexCount > (bytes.size() - indexOffset) / 12) {
		return 0;
	}
	uint64_t low = 0, high = indexCount;
	while (low < high) {
		auto mid = (low + high) / 2;
		if (at(indexOffset + mid * 12).word(4) <= offset) {
			low = mid + 1;
		} else {
			high = mid;
		}
	}
	if (!low || low == indexCount) {
		return 0;
	}
	auto index = at(indexOffset + (low - 1) * 12);
	auto start = index.word(4), pageOffset = index.word(4);
	auto page = at(pageOffset);
	auto kind = page.word(4), entryOffset = page.word(2), count = page.word(2);
	auto encodingOffset = kind == 3 ? page.word(2) : 0;
	auto encodingCount = kind == 3 ? page.word(2) : 0;
	auto stride = kind == 3 ? 4 : 8;
	auto entries = pageOffset + entryOffset;
	if (!page.ok || (kind != 2 && kind != 3) || entries > bytes.size()
			|| count > (bytes.size() - entries) / stride) {
		return 0;
	}
	low = 0;
	high = count;
	while (low < high) {
		auto mid = (low + high) / 2;
		auto value = at(entries + mid * stride).word(4);
		auto address = kind == 3 ? start + (value & 0xffffff) : value;
		if (address <= offset) {
			low = mid + 1;
		} else {
			high = mid;
		}
	}
	if (!low) {
		return 0;
	}
	auto entry = at(entries + (low - 1) * stride);
	auto value = entry.word(4);
	if (kind == 2) {
		return uint32_t(entry.word(4));
	}
	auto code = value >> 24;
	if (code < commonCount) {
		return uint32_t(at(commonOffset + code * 4).word(4));
	}
	code -= commonCount;
	return code < encodingCount ? uint32_t(at(pageOffset + encodingOffset + code * 4).word(4)) : 0;
}

bool unwindCompact(const Minidump &dump, const Image &image, uint64_t offset, RegistersAt &regs) {
	auto encoding = compactEncoding(image, offset);
	auto mode = encoding & 0x0f000000;
	auto arm = regs.ip == 32;
	if (mode == (arm ? 0x04000000 : 0x01000000)) {
		return unwindFramePointer(dump, regs);
	}
	if (mode != 0x02000000) {
		return false;
	}
	auto size = arm ? ((encoding >> 12) & 0xfff) * 16 : ((encoding >> 16) & 0xff) * 8;
	uint64_t nextSp = 0, pc = 0;
	if (__builtin_add_overflow(regs.values[regs.sp], size, &nextSp)) {
		return false;
	}
	if (arm) {
		if (!regs.has(30)) {
			return false;
		}
		pc = regs.values[30];
	} else if (!size || !readWord(dump, nextSp - 8, pc)) {
		return false;
	}
	if ((!size && pc == regs.values[regs.ip]) || !pc) {
		return false;
	}
	regs.mask &= uint64_t(1) << regs.fp;
	regs.set(regs.ip, pc);
	regs.set(regs.sp, nextSp);
	return true;
}

Text moduleName(const ModuleInfo &module) {
	Text out;
	for (size_t i = 0; i < module.name.size();) {
		uint8_t consumed = 0;
		auto c = sprt::unicode::utf16Decode32(module.name.data() + i, module.name.size() - i,
				consumed);
		sprt::unicode::utf8EncodeCb([&](char v) { out.push_back(v); }, c);
		i += consumed ? consumed : 1;
	}
	return out;
}

StackTrace unwindDwarf(const Minidump &dump, uint32_t tid, StringView symbolRoot, bool mac) {
	StackTrace trace;
	const Registers *source = nullptr;
	for (const auto &thread : dump.getThreads()) {
		if (thread.id == tid) {
			source = tid == dump.getException().threadId ? &dump.getException().registers
														 : &thread.registers;
			break;
		}
	}
	if (!source) {
		trace.reason = "thread not found";
		return trace;
	}

	auto regs = fromDump(dump.getArchitecture(), *source);
	auto modules = dump.getModules();
	Vector<Image> images(modules.size());
	size_t opened = 0;
	for (unsigned depth = 0; depth < 128; ++depth) {
		auto pc = regs.values[regs.ip], sp = regs.values[regs.sp];
		if (!pc) {
			trace.reason = "end of stack";
			return trace;
		}
		for (const auto &frame : trace.frames) {
			if (frame.pc == pc && frame.sp == sp) {
				trace.reason = "cyclic stack";
				return trace;
			}
		}
		auto lookup = depth ? pc - 1 : pc;
		StackFrame frame;
		frame.pc = pc;
		frame.sp = sp;
		bool advanced = false, haveSymbols = false;
		for (size_t i = 0; i < modules.size(); ++i) {
			const auto &module = modules[i];
			if (lookup < module.base || lookup - module.base >= module.size) {
				continue;
			}

			frame.module = moduleName(module);
			frame.moduleOffset = lookup - module.base;
			auto &image = images[i];
			if (!image.tried && !symbolRoot.empty() && opened < 32) {
				++opened;
				if (mac) {
					loadMachImage(symbolRoot, module, dump.getArchitecture(), image);
				} else {
					loadImage(symbolRoot, module, dump.getArchitecture(), image);
				}
			}
			haveSymbols = image.present;
			if (haveSymbols && frame.moduleOffset <= UINT64_MAX - image.base) {
				auto relative = frame.moduleOffset + image.base;
				auto name = symbolAt(image, relative);
				if (!name.empty()) {
					frame.function.assign(name.data(), name.size());
				}
				lineAt(image, relative, frame);
				advanced = unwindCfi(dump, image, relative, regs)
						|| (mac && unwindCompact(dump, image, frame.moduleOffset, regs));
			}
			break;
		}
		trace.frames.emplace_back(sprt::move(frame));
		if (!advanced && !unwindFramePointer(dump, regs)) {
			trace.reason = haveSymbols ? "unavailable stack memory or unsupported CFI"
									   : "no matching symbols or usable frame pointer";
			return trace;
		}
	}
	trace.reason = "frame limit reached";
	return trace;
}

} // namespace

StackTrace unwindLinux(const Minidump &dump, uint32_t tid, StringView symbolRoot) {
	if (dump.getPlatform() != Platform::Linux && dump.getPlatform() != Platform::Android) {
		return {{}, "ELF stack unwinding is supported for Linux and Android"};
	}
	return unwindDwarf(dump, tid, symbolRoot, false);
}

StackTrace unwindMacOS(const Minidump &dump, uint32_t tid, StringView symbolRoot) {
	if (dump.getPlatform() != Platform::MacOS) {
		return {{}, "Mach-O stack unwinding is supported for macOS"};
	}
	return unwindDwarf(dump, tid, symbolRoot, true);
}

} // namespace stappler::crash
