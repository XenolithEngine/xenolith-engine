// SPDX-License-Identifier: MIT

Cursor machCursor(SpanView<uint8_t> bytes, uint64_t offset) {
	if (offset >= bytes.size()) {
		return {nullptr, 0, false};
	}
	return {bytes.data() + offset, bytes.size() - size_t(offset)};
}

uint64_t machBigEndian(Cursor &c, unsigned width) {
	auto little = c.word(width);
	uint64_t value = 0;
	for (unsigned i = 0; i < width; ++i) {
		value = (value << 8) | (little & 0xff);
		little >>= 8;
	}
	return value;
}

struct MachSlice {
	File &file;
	uint64_t start = 0;
	uint64_t size = 0;

	Bytes bytes(uint64_t offset, uint64_t length) const {
		return offset <= size && length <= size - offset ? file.bytes(start + offset, length)
														 : Bytes();
	}

	bool select(uint32_t cpu) {
		size = file.size;
		auto head = bytes(0, 8);
		Cursor c{head.data(), head.size()};
		auto magic = machBigEndian(c, 4);
		if (magic != 0xcafe'babe && magic != 0xcafe'babf) {
			return c.ok;
		}
		auto wide = magic == 0xcafe'babf;
		auto count = machBigEndian(c, 4);
		auto stride = wide ? 32 : 20;
		if (count > 64) {
			return false;
		}
		auto table = bytes(8, count * stride);
		Cursor slices{table.data(), table.size()};
		for (uint64_t i = 0; i < count; ++i) {
			auto slice = slices.take(stride);
			auto type = machBigEndian(slice, 4);
			slice.word(4);
			auto offset = machBigEndian(slice, wide ? 8 : 4);
			auto length = machBigEndian(slice, wide ? 8 : 4);
			if (slice.ok && type == cpu && offset <= size && length <= size - offset) {
				start = offset;
				size = length;
				return true;
			}
		}
		return false;
	}
};

struct MachSection {
	uint64_t address = 0;
	uint64_t size = 0;
	uint32_t offset = 0;
	bool instructions = false;
};

StringView machName(Cursor &c) {
	auto value = c.take(16);
	if (!value.ok) {
		return {};
	}
	size_t length = 0;
	while (length < value.left && value.p[length]) { ++length; }
	return StringView(reinterpret_cast<const char *>(value.p), length);
}

void machSymbols(const MachSlice &slice, Cursor table, const Vector<MachSection> &sections,
		SymbolTable &symbols) {
	auto offset = table.word(4), count = table.word(4), strings = table.word(4);
	auto stringSize = table.word(4);
	if (!table.ok || count > 2'000'000) {
		return;
	}
	auto records = slice.bytes(offset, count * 16);
	auto names = slice.bytes(strings, stringSize);
	if (records.empty() || names.empty()) {
		return;
	}
	Vector<Symbol> entries;
	Cursor c{records.data(), records.size()};
	while (c.left >= 16) {
		auto name = c.word(4), type = c.word(1), section = c.word(1);
		c.word(2);
		auto address = c.word(8);
		if ((type & 0xee) != 0x0e || !section || section > sections.size()
				|| name >= names.size()) {
			continue;
		}
		const auto &code = sections[section - 1];
		if (!code.instructions || address < code.address || address - code.address >= code.size) {
			continue;
		}
		auto length = code.size - (address - code.address);
		entries.emplace_back(Symbol{address, length, uint32_t(name)});
	}
	if (entries.empty()) {
		return;
	}
	sprt::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
		return a.start < b.start || (a.start == b.start && a.name < b.name);
	});
	for (size_t i = 1; i < entries.size(); ++i) {
		auto &prev = entries[i - 1];
		auto distance = entries[i].start - prev.start;
		if (distance < prev.size) {
			prev.size = distance;
		}
	}
	symbols.entries = sprt::move(entries);
	symbols.strings = sprt::move(names);
}

bool loadMach(const Text &path, Architecture arch, SpanView<uint8_t> uuid, Image &image,
		bool debug) {
	const uint32_t cpu = arch == Architecture::Arm64 ? 0x0100'000c : 0x0100'0007;
	File file(path);
	MachSlice slice{file};
	if (!slice.select(cpu)) {
		return false;
	}
	auto head = slice.bytes(0, 32);
	Cursor header{head.data(), head.size()};
	if (header.word(4) != 0xfeed'facf || header.word(4) != cpu) {
		return false;
	}
	header.word(4);
	auto type = header.word(4), count = header.word(4), commandSize = header.word(4);
	if (!header.ok || (debug ? type != 10 : (type != 2 && type != 6 && type != 8)) || count > 16'384
			|| commandSize > 4 * 1'024 * 1'024) {
		return false;
	}
	auto commandBytes = slice.bytes(32, commandSize);
	Cursor commands{commandBytes.data(), commandBytes.size()};
	Vector<MachSection> sections;
	MachSection lines, frames, compact;
	Cursor table{nullptr, 0, false};
	uint64_t base = 0;
	bool matched = false, text = false;
	for (size_t i = 0; i < count; ++i) {
		auto command = commands.word(4), length = commands.word(4);
		if (!commands.ok || length < 8) {
			return false;
		}
		auto data = commands.take(length - 8);
		if (!data.ok) {
			return false;
		}
		if (command == 0x1b && data.left >= 16) {
			matched = __builtin_memcmp(data.p, uuid.data(), 16) == 0;
		} else if (command == 2) {
			table = data;
		} else if (command == 0x19) {
			auto segment = machName(data);
			auto address = data.word(8);
			data.word(8);
			data.word(8);
			data.word(8);
			data.word(8);
			auto sectionCount = data.word(4);
			data.word(4);
			if (!data.ok || sectionCount > data.left / 80
					|| sections.size() + sectionCount > 4'096) {
				return false;
			}
			if (segment == "__TEXT") {
				base = address;
				text = true;
			}
			for (size_t j = 0; j < sectionCount; ++j) {
				auto sec = data.take(80);
				auto name = machName(sec), owner = machName(sec);
				MachSection info;
				info.address = sec.word(8);
				info.size = sec.word(8);
				info.offset = sec.word(4);
				sec.take(12);
				auto flags = sec.word(4);
				info.instructions = (flags & 0x8000'0400) != 0;
				sections.emplace_back(info);
				if (owner == "__DWARF" && name == "__debug_line") {
					lines = info;
				} else if (owner == "__TEXT" && name == "__eh_frame") {
					frames = info;
				} else if (owner == "__TEXT" && name == "__unwind_info") {
					compact = info;
				}
			}
		}
	}
	if (!matched || (!debug && !text)) {
		return false;
	}
	if (!debug) {
		image.base = base;
		image.frames = slice.bytes(frames.offset, frames.size);
		image.frameAddress = frames.address;
		image.compact = slice.bytes(compact.offset, compact.size);
	}
	if (lines.size) {
		auto data = slice.bytes(lines.offset, lines.size);
		if (!data.empty()) {
			image.lines = sprt::move(data);
		}
	}
	machSymbols(slice, table, sections, image.symbols);
	return true;
}

bool loadMachImage(StringView root, const ModuleInfo &mod, Architecture arch, Image &image) {
	image.tried = true;
	const auto &cv = mod.codeView;
	if (cv.size() < 24 || __builtin_memcmp(cv.data(), "RSDS", 4) != 0
			|| Cursor{cv.data() + 20, 4}.word(4) != 0) {
		return false;
	}
	constexpr uint8_t Order[] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
	constexpr char Hex[] = "0123456789abcdef";
	uint8_t uuid[16];
	Text path(root.data(), root.size());
	path.append("/.uuid/");
	for (size_t i = 0; i < sizeof(uuid); ++i) {
		uuid[i] = cv[4 + Order[i]];
		path.push_back(Hex[uuid[i] >> 4]);
		path.push_back(Hex[uuid[i] & 15]);
	}
	auto id = SpanView<uint8_t>(uuid, sizeof(uuid));
	if (!loadMach(path + "/image", arch, id, image, false)) {
		return false;
	}
	loadMach(path + "/symbols", arch, id, image, true);
	return image.present = true;
}
