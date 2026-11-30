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
#include <sprt/c/__sprt_stdlib.h>
#include <sprt/runtime/unicode.h>

namespace sp = STAPPLER_VERSIONIZED_NAMESPACE;
using namespace sp::crash;
using sprt::StringView;
using U64 = unsigned long long;

namespace {
bool readFile(void *file, uint64_t offset, uint8_t *data, size_t size) {
	auto fp = static_cast<__sprt_FILE *>(file);
	return offset <= INT64_MAX && __sprt_fseeko(fp, offset, 0) == 0
			&& __sprt_fread(data, 1, size, fp) == size;
}

const char *coverage(Coverage value) {
	switch (value) {
	case Coverage::Mini: return "mini";
	case Coverage::Full: return "full";
	case Coverage::Partial: return "partial";
	case Coverage::Emergency: return "emergency";
	default: return "unknown";
	}
}

bool number(const char *str, uint64_t &out) {
	if (*str < '0' || *str > '9') {
		return false;
	}
	const bool hex = str[0] == '0' && (str[1] == 'x' || str[1] == 'X');
	if (hex) {
		str += 2;
	}
	if (!*str) {
		return false;
	}
	out = 0;
	for (; *str; ++str) {
		auto c = *str;
		unsigned digit = c >= '0' && c <= '9' ? c - '0'
				: c >= 'a' && c <= 'f'		  ? c - 'a' + 10
				: c >= 'A' && c <= 'F'		  ? c - 'A' + 10
											  : 16;
		unsigned radix = hex ? 16 : 10;
		if (digit >= radix || out > (UINT64_MAX - digit) / radix) {
			return false;
		}
		out = out * radix + digit;
	}
	return true;
}

int usage() {
	__sprt_fprintf(__sprt_stderr_impl(),
			"usage: xldump verify|info|threads <dump>\n"
			"       xldump stack <dump> [--thread <tid>] [--symbols <directory>]\n"
			"       xldump memory <dump> <address> <size>\n");
	return 2;
}

int execute(const Minidump &dump, int argc, const char *argv[]) {
	StringView command(argv[1]);
	const auto &fault = dump.getException();
	auto reason = dump.getCoverageReason();
	if (argc == 3 && command == "verify") {
		__sprt_printf("valid %s%.*s%.*s\n", coverage(dump.getCoverage()), !reason.empty(), " ",
				int(reason.size()), reason.empty() ? "" : reason.data());
		return 0;
	}
	if (argc == 3 && command == "info") {
		__sprt_printf("coverage %s\n", coverage(dump.getCoverage()));
		if (!reason.empty()) {
			__sprt_printf("reason %.*s\n", int(reason.size()), reason.data());
		}
		__sprt_printf("architecture %s\nplatform 0x%x\nexception %u thread %u pc 0x%llx\n",
				dump.getArchitecture() == Architecture::Arm64 ? "aarch64" : "x86-64",
				unsigned(dump.getPlatform()), fault.code, fault.threadId, U64(fault.registers.pc));
		if (dump.getPlatform() == Platform::Windows) {
			__sprt_printf("SEH flags=0x%x", fault.flags);
			for (auto value : fault.parameters) {
				__sprt_printf(" 0x%llx", U64(value));
			}
			__sprt_putchar('\n');
		} else if (dump.getPlatform() == Platform::MacOS && fault.parameters.size() == 4) {
			__sprt_printf("Mach flags=0x%x signal=%u si_code=%d address=0x%llx syndrome=0x%x\n",
					fault.flags,
					unsigned(fault.parameters[0]), int(fault.parameters[1]), U64(fault.parameters[2]),
					unsigned(fault.parameters[3]));
		}
		for (const auto &module : dump.getModules()) {
			__sprt_printf("module 0x%llx size 0x%x ", U64(module.base), module.size);
			for (size_t i = 0; i < module.name.size();) {
				uint8_t used = 0;
				auto c = sprt::unicode::utf16Decode32(module.name.data() + i,
						module.name.size() - i, used);
				sprt::unicode::utf8EncodeCb([](char byte) { __sprt_putchar(byte); }, c);
				i += used ? used : 1;
			}
			__sprt_putchar('\n');
		}
		for (const auto &region : dump.getRegions()) {
			__sprt_printf("region 0x%llx 0x%llx protect=0x%x\n", U64(region.range.address),
					U64(region.range.size), region.protection);
		}
		for (const auto &range : dump.getMemoryRanges()) {
			__sprt_printf("memory 0x%llx 0x%llx\n", U64(range.address), U64(range.size));
		}
		return 0;
	}
	if (argc == 3 && command == "threads") {
		for (const auto &thread : dump.getThreads()) {
			const bool crashed = thread.id == fault.threadId;
			const auto &r = crashed ? fault.registers : thread.registers;
			__sprt_printf("%c %u pc=0x%llx sp=0x%llx\n", crashed ? '*' : ' ', thread.id, U64(r.pc),
					U64(r.sp));
		}
		return 0;
	}
	if (command == "stack") {
		uint64_t thread = fault.threadId;
		StringView directory;
		for (int i = 3; i < argc; i += 2) {
			if (i + 1 >= argc) {
				return usage();
			}
			StringView option(argv[i]);
			if (option == "--thread") {
				if (!number(argv[i + 1], thread) || thread > UINT32_MAX) {
					return usage();
				}
			} else if (option == "--symbols") {
				directory = argv[i + 1];
			} else {
				return usage();
			}
		}
		StackTrace stack;
		switch (dump.getPlatform()) {
		case Platform::Windows: stack = unwindWindows(dump, uint32_t(thread), directory); break;
		case Platform::MacOS: stack = unwindMacOS(dump, uint32_t(thread), directory); break;
		default: stack = unwindLinux(dump, uint32_t(thread), directory); break;
		}
		for (size_t i = 0; i < stack.frames.size(); ++i) {
			const auto &frame = stack.frames[i];
			__sprt_printf("#%zu 0x%llx sp=0x%llx", i, U64(frame.pc), U64(frame.sp));
			if (!frame.module.empty()) {
				__sprt_printf(" %s+0x%llx", frame.module.c_str(), U64(frame.moduleOffset));
			}
			if (!frame.function.empty()) {
				__sprt_printf(" %s", frame.function.c_str());
			}
			if (!frame.source.empty()) {
				__sprt_printf(" %s:%u", frame.source.c_str(), frame.line);
			}
			__sprt_putchar('\n');
		}
		__sprt_printf("stop: %s\n", stack.reason.c_str());
		return stack.frames.empty() ? 1 : 0;
	}
	if (argc == 5 && command == "memory") {
		uint64_t address, size;
		if (!number(argv[3], address) || !number(argv[4], size) || size > UINT64_MAX - address) {
			return usage();
		}
		for (auto cursor = address; cursor < address + size;) {
			auto count = dump.memoryAvailable(cursor);
			if (!count) {
				__sprt_fprintf(__sprt_stderr_impl(), "memory not captured at 0x%llx\n", U64(cursor));
				return 1;
			}
			cursor += sprt::min(count, address + size - cursor);
		}
		uint8_t buffer[16];
		while (size) {
			auto count = size_t(sprt::min(size, uint64_t(sizeof(buffer))));
			if (!dump.readMemory(address, buffer, count)) {
				return 2;
			}
			__sprt_printf("0x%llx:", U64(address));
			for (size_t i = 0; i < count; ++i) { __sprt_printf(" %02x", unsigned(buffer[i])); }
			__sprt_putchar('\n');
			address += count;
			size -= count;
		}
		return 0;
	}
	return usage();
}
} // namespace

int main(int argc, const char *argv[]) {
	return sp::perform_main(argc, argv, [&] {
		if (argc < 3) {
			return usage();
		}
		auto file = __sprt_fopen(argv[2], "rb");
		if (!file) {
			__sprt_perror(argv[2]);
			return 2;
		}
		int result = 2;
		if (__sprt_fseeko(file, 0, 2) == 0) {
			auto size = __sprt_ftello(file);
			Minidump dump;
			if (size >= 0 && dump.open({file, readFile, uint64_t(size)})) {
				result = execute(dump, argc, argv);
			} else {
				__sprt_fprintf(__sprt_stderr_impl(), "%s: malformed or unsupported minidump\n", argv[2]);
				result = 1;
			}
		}
		__sprt_fclose(file);
		return result;
	});
}
