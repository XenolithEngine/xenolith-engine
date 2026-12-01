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
#include <sprt/c/__sprt_signal.h>
#include <sprt/c/__sprt_unistd.h>
#include <sprt/c/__sprt_time.h>
#include <sprt/c/sys/__sprt_mman.h>
#include <sprt/cxx/atomic>
#include <sprt/cxx/thread>
#include <sprt/c/__sprt_string.h>
#include <sprt/runtime/utils/dso.h>

#if SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
#include <sprt/wrappers/windows/windows.h>
#include <sprt/wrappers/windows/tlhelp32.h>
#endif

using namespace sprt::crash;
using STAPPLER_VERSIONIZED_NAMESPACE::crash::DumpInput;
using STAPPLER_VERSIONIZED_NAMESPACE::crash::Minidump;
namespace sp = STAPPLER_VERSIONIZED_NAMESPACE;

namespace {

constexpr uint64_t Stack = 0x7000'1000;
constexpr uint64_t Heap = 0x9'0000'0000;
constexpr uint64_t Image = 0x40'0000;
constexpr uint64_t Large = 0x1'0000'0000;
constexpr uint8_t Marker = 0x5a;
constexpr uint32_t ThreadId = 42;

struct File {
	__sprt_FILE *file = nullptr;
	bool sparse = false;
};

bool writeFile(void *opaque, uint64_t offset, const uint8_t *p, size_t size) {
	auto &out = *static_cast<File *>(opaque);
	// Zero-filled chunks in the large test represent holes in a synthetic snapshot.
	if (out.sparse && offset >= 16'384 && size == 16'384 && p[0] == 0) {
		return true;
	}
	return offset <= INT64_MAX && __sprt_fseeko(out.file, offset, 0) == 0
			&& __sprt_fwrite(p, 1, size, out.file) == size;
}

#if SPRT_LINUX
bool readFile(void *opaque, uint64_t offset, uint8_t *p, size_t size) {
	auto &in = *static_cast<File *>(opaque);
	return offset <= INT64_MAX && __sprt_fseeko(in.file, offset, 0) == 0
			&& __sprt_fread(p, 1, size, in.file) == size;
}

#endif

bool readFixtureMemory(void *, uint64_t address, uint8_t *p, size_t size) {
	__sprt_memset(p, address >= Stack + 64 && address < Heap ? 0 : Marker, size);
	return true;
}

using Buffer = sprt::__malloc_vector<uint8_t>;

bool writeBuffer(void *opaque, uint64_t offset, const uint8_t *p, size_t size) {
	auto &buffer = *static_cast<Buffer *>(opaque);
	if (offset > SIZE_MAX || size > SIZE_MAX - offset) {
		return false;
	}
	if (offset + size > buffer.size()) {
		buffer.resize(offset + size);
	}
	__sprt_memcpy(buffer.data() + offset, p, size);
	return true;
}

bool readBuffer(void *opaque, uint64_t offset, uint8_t *p, size_t size) {
	const auto &buffer = *static_cast<const Buffer *>(opaque);
	if (offset > buffer.size() || size > buffer.size() - offset) {
		return false;
	}
	__sprt_memcpy(p, buffer.data() + offset, size);
	return true;
}

bool fixture(DumpOutput output, Platform platform, Architecture architecture, Coverage coverage,
		bool sparse = false) {
	Thread thread;
	thread.id = ThreadId;
	thread.registers.pc = Image + 0x120;
	thread.registers.sp = Stack + 8;
	thread.registers.flags = 0x202;
	thread.registers.integer[0] = 0x1122'3344;
	thread.stack = {Stack, coverage == Coverage::Emergency ? uint64_t(0) : uint64_t(64)};
	const char16_t name[] = u"crash-fixture";
	const uint8_t elf[] = {0x4c, 0x45, 0x70, 0x42, 0x12, 0x34, 0x56, 0x78};
	const uint8_t pdb[] = {'R', 'S', 'D', 'S', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
		16, 1, 0, 0, 0, 't', '.', 'p', 'd', 'b', 0};
	Module module{Image, 0x1000, 0, {name, 13},
		platform == Platform::Windows ? sprt::BytesView(pdb, sizeof(pdb))
									  : sprt::BytesView(elf, sizeof(elf))};
	Snapshot snapshot;
	snapshot.architecture = architecture;
	snapshot.platform = platform;
	snapshot.coverage = coverage;
	if (coverage == Coverage::Partial) {
		snapshot.coverageReason = "read budget exhausted";
	} else if (coverage == Coverage::Emergency) {
		snapshot.coverageReason = "collector unavailable";
	}
	const uint64_t parameters[] = {1, 0x10};
	snapshot.exception = {ThreadId, platform == Platform::Windows ? 0xc000'0005u : 11u,
		thread.registers.pc, {parameters, 2}};
	snapshot.threads = {&thread, 1};
	if (coverage != Coverage::Emergency) {
		snapshot.modules = {&module, 1};
	}
	MemoryRange ranges[] = {{Stack, 64}, {Heap, 16}};
	if (sparse) {
		// Keep the first 64 bytes separate so the zero-filled range starts on a chunk boundary.
		ranges[0] = {Stack + 64, Large};
	}
	MemoryRegion regions[] = {{ranges[0], 4, 0x1000, 0x2'0000}, {ranges[1], 4, 0x1000, 0x2'0000}};
	if (coverage == Coverage::Full || coverage == Coverage::Partial) {
		snapshot.regions = {regions, 2};
		snapshot.memory = {ranges, coverage == Coverage::Full ? size_t(2) : size_t(1)};
	}
	return writeMinidump(snapshot, {nullptr, readFixtureMemory}, output);
}

#if SPRT_LINUX
uint64_t fileSize(File &file) {
	if (__sprt_fseeko(file.file, 0, 2) != 0) {
		return 0;
	}
	auto end = __sprt_ftello(file.file);
	return end < 0 ? 0 : uint64_t(end);
}

#endif

uint32_t get32(const uint8_t *value) {
	return uint32_t(value[0]) | (uint32_t(value[1]) << 8) | (uint32_t(value[2]) << 16)
			| (uint32_t(value[3]) << 24);
}

#if SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
[[clang::noinline]] void overflowWindows(unsigned depth) {
	volatile unsigned char page[4'096];
	page[0] = depth;
	page[sizeof(page) - 1] = depth >> 8;
	__asm__ volatile("" : : "r"(&page[0]) : "memory");
	if (depth != 0) {
		overflowWindows(depth - 1);
	}
	__asm__ volatile("" : : "r"(&page[0]), "r"(page[sizeof(page) - 1]) : "memory");
}

[[clang::noinline]] void crashWindowsLeaf(volatile uint32_t *pointer) {
	*pointer = 42;
}

[[clang::noinline]] void crashWindowsCaller(volatile uint32_t *pointer) {
	crashWindowsLeaf(pointer);
	__asm__ volatile("" : : "r"(pointer) : "memory");
}

DWORD WINAPI holdWindowsThread(void *data) {
	volatile uint64_t marker = 0x247d'26ff'da13'511aull;
	WaitForSingleObject(static_cast<HANDLE>(data), INFINITE);
	return unsigned(marker);
}

HANDLE s_winResume = nullptr;
HANDLE s_winWorker = nullptr;

LONG WINAPI verifyWindowsRecovery(EXCEPTION_POINTERS *info) {
	DWORD workerCode = 0;
	auto ok = s_winResume && s_winWorker && SetEvent(s_winResume)
			&& WaitForSingleObject(s_winWorker, 2'000) == WAIT_OBJECT_0
			&& GetExitCodeThread(s_winWorker, &workerCode) && workerCode == 0xda13'511a;
	TerminateProcess(GetCurrentProcess(), ok ? info->ExceptionRecord->ExceptionCode : 91);
	return __SPRT_EXCEPTION_CONTINUE_SEARCH;
}

bool disruptWindowsCollector(bool timeout) {
	auto processes = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	PROCESSENTRY32W process{};
	process.dwSize = sizeof(process);
	DWORD pid = 0;
	if (processes != INVALID_HANDLE_VALUE) {
		if (Process32FirstW(processes, &process)) {
			do {
				if (process.th32ParentProcessID == GetCurrentProcessId()) {
					pid = process.th32ProcessID;
					break;
				}
			} while (Process32NextW(processes, &process));
		}
		CloseHandle(processes);
	}
	if (!pid) {
		return false;
	}
	if (!timeout) {
		auto helper = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
		auto ok = helper && TerminateProcess(helper, 11)
				&& WaitForSingleObject(helper, 2'000) == WAIT_OBJECT_0;
		if (helper) { CloseHandle(helper); }
		return ok;
	}
	auto threads = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	if (threads == INVALID_HANDLE_VALUE) {
		return false;
	}
	THREADENTRY32 entry{};
	entry.dwSize = sizeof(entry);
	bool suspended = false;
	if (Thread32First(threads, &entry)) {
		do {
			if (entry.th32OwnerProcessID != pid) {
				continue;
			}
			auto helper = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
			if (helper) {
				suspended |= SuspendThread(helper) != DWORD(-1);
				CloseHandle(helper);
			}
		} while (Thread32Next(threads, &entry));
	}
	CloseHandle(threads);
	return suspended;
}

int handleWindowsFault() {
	__try {
		crashWindowsCaller(reinterpret_cast<volatile uint32_t *>(uintptr_t(0x10)));
	} __except (1) {
		return 0;
	}
	return 2;
}

int crashWindows(sprt::StringView scenario) {
	if (scenario == "worker-overflow") {
		auto thread = CreateThread(nullptr, 0, +[](void *) -> DWORD {
			if (!sprt::registerCrashThread()) {
				return 92;
			}
			overflowWindows(65'536);
			return 0;
		}, nullptr, 0, nullptr);
		if (!thread) {
			return 2;
		}
		DWORD code = 0;
		auto result = WaitForSingleObject(thread, 10'000);
		GetExitCodeThread(thread, &code);
		CloseHandle(thread);
		__sprt_printf("overflow worker wait=%lu status=0x%08lx\n",
				static_cast<unsigned long>(result), static_cast<unsigned long>(code));
		return 2;
	}
	if (scenario == "handled") {
		return handleWindowsFault();
	}
	if (scenario == "collector-dead" || scenario == "collector-timeout") {
		s_winResume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		s_winWorker = s_winResume ? CreateThread(nullptr, 0, holdWindowsThread, s_winResume, 0,
				nullptr) : nullptr;
		if (!s_winWorker || !disruptWindowsCollector(scenario == "collector-timeout")) {
			return 2;
		}
	}
	if (scenario == "normal") {
		return 0;
	}
	if (scenario == "abort") {
		__sprt_abort();
	}
	if (scenario == "terminate") {
		std::terminate();
	}
	if (scenario == "markers") {
		auto event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		auto worker = event ? CreateThread(nullptr, 0, holdWindowsThread, event, 0, nullptr) : nullptr;
		SYSTEM_INFO system{};
		GetSystemInfo(&system);
		auto memory = static_cast<uint64_t *>(VirtualAlloc(nullptr, system.dwPageSize * 2u,
				MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
		DWORD old = 0;
		wchar_t path[1024]{};
		DWORD length = GetEnvironmentVariableW(L"XL_CRASH_FIXTURE_FILE", path, 1024);
		auto file = length && length < 1024 ? CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
				FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
				nullptr) : INVALID_HANDLE_VALUE;
		auto mapping = file != INVALID_HANDLE_VALUE
				? CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 0, nullptr) : nullptr;
		auto view = mapping ? static_cast<uint64_t *>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS,
				0, 0, sizeof(uint64_t))) : nullptr;
		if (!worker || !memory || !view || !VirtualProtect(
				reinterpret_cast<uint8_t *>(memory) + system.dwPageSize, system.dwPageSize,
				PAGE_READWRITE | PAGE_GUARD, &old)) {
			return 2;
		}
		*memory = 0x9b15'5603'6d70'cc72ull;
		*view = 0x1684'cd95'c73b'4872ull;
		__sprt_printf("HEAP=0x%llx MAP=0x%llx GUARD=0x%llx TID=%u\n",
				static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(memory)),
				static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(view)),
				static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(memory) + system.dwPageSize),
				GetThreadId(worker));
		__sprt_fflush(__sprt_stdout_impl());
	}
	auto bad = reinterpret_cast<volatile uint32_t *>(uintptr_t(0x10));
	crashWindowsCaller(bad);
	return 2;
}

int superviseWindows(sprt::StringView scenario) {
	wchar_t program[32'768]{};
	auto length = GetModuleFileNameW(nullptr, program, 32'768);
	if (!length || length >= 32'768 || scenario.size() > 32) {
		return 2;
	}
	wchar_t command[80] = L"crashtest --crash-windows ";
	size_t offset = sizeof(L"crashtest --crash-windows ") / sizeof(wchar_t) - 1;
	for (char ch : scenario) {
		if (!((ch >= 'a' && ch <= 'z') || ch == '-')) {
			return 2;
		}
		command[offset++] = ch;
	}
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION child{};
	if (!CreateProcessW(program, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
			&child)) {
		return 2;
	}
	DWORD code = 0;
	bool done = WaitForSingleObject(child.hProcess, 20'000) == WAIT_OBJECT_0
			&& GetExitCodeProcess(child.hProcess, &code);
	if (!done) {
		TerminateProcess(child.hProcess, 2);
	}
	CloseHandle(child.hThread);
	CloseHandle(child.hProcess);
	__sprt_printf("EXIT=0x%08lx\n", static_cast<unsigned long>(code));
	return done ? 0 : 2;
}

bool emitNativeWindows(const char *path) {
	auto base = reinterpret_cast<const uint8_t *>(GetModuleHandleW(nullptr));
	if (!base) {
		return false;
	}
	const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
	const auto *pe = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
	const auto &debug = pe->OptionalHeader.DataDirectory[__SPRT_IMAGE_DIRECTORY_ENTRY_DEBUG];
	const auto imageSize = pe->OptionalHeader.SizeOfImage;
	if (debug.VirtualAddress > imageSize || debug.Size > imageSize - debug.VirtualAddress) {
		return false;
	}
	sprt::BytesView codeView;
	// IMAGE_DEBUG_DIRECTORY is 28 bytes. AddressOfRawData is an image-relative RVA.
	for (uint32_t i = 0; i + 28 <= debug.Size; i += 28) {
		const auto *entry = base + debug.VirtualAddress + i;
		auto length = get32(entry + 16);
		auto offset = get32(entry + 20);
		if (get32(entry + 12) == 2 && length >= 25 && offset <= imageSize
				&& length <= imageSize - offset && get32(base + offset) == 0x5344'5352) {
			codeView = sprt::BytesView(base + offset, length);
			break;
		}
	}
	if (codeView.empty()) {
		return false;
	}

	CONTEXT ctx{};
	RtlCaptureContext(&ctx);
	Thread thread;
	thread.id = GetCurrentThreadId();
	auto &regs = thread.registers;
	regs.pc = ctx.Rip;
	regs.sp = ctx.Rsp;
	regs.flags = ctx.EFlags;
	regs.codeSegment = ctx.SegCs;
	regs.stackSegment = ctx.SegSs;
	const uint64_t values[] = {ctx.Rax, ctx.Rcx, ctx.Rdx, ctx.Rbx, ctx.Rsp, ctx.Rbp, ctx.Rsi,
		ctx.Rdi, ctx.R8, ctx.R9, ctx.R10, ctx.R11, ctx.R12, ctx.R13, ctx.R14, ctx.R15};
	__sprt_memcpy(regs.integer, values, sizeof(values));
	thread.stack = {regs.sp, 256};
	const char16_t name[] = u"crashtest.exe";
	Module module{reinterpret_cast<uintptr_t>(base), imageSize, pe->FileHeader.TimeDateStamp,
		{name, 13}, codeView};
	Snapshot snapshot;
	snapshot.platform = Platform::Windows;
	OSVERSIONINFOW version{};
	version.dwOSVersionInfoSize = sizeof(version);
	if (GetVersionExW(&version)) {
		snapshot.osMajor = version.dwMajorVersion;
		snapshot.osMinor = version.dwMinorVersion;
		snapshot.osBuild = version.dwBuildNumber;
	}
	snapshot.threads = {&thread, 1};
	snapshot.modules = {&module, 1};
	const uint64_t parameters[] = {1, 0x10};
	snapshot.exception = {thread.id, 0xc000'0005, regs.pc, {parameters, 2}};
	File file{__sprt_fopen(path, "wb")};
	if (!file.file) {
		return false;
	}
	auto read = +[](void *, uint64_t address, uint8_t *out, size_t size) {
		__sprt_memcpy(out, reinterpret_cast<const void *>(address), size);
		return true;
	};
	bool ok = writeMinidump(snapshot, {nullptr, read}, {&file, writeFile});
	if (__sprt_fclose(file.file) != 0 || !ok) {
		return false;
	}
	__sprt_printf("TID=%u PC=0x%llx SP=0x%llx\n", thread.id,
			static_cast<unsigned long long>(regs.pc), static_cast<unsigned long long>(regs.sp));
	return true;
}

bool nativeWindowsStreams(const char *path, bool full) {
	wchar_t wide[32'768]{};
	if (!MultiByteToWideChar(65001, 8, path, -1, wide, 32'768)) {
		return false;
	}
	auto file = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
			FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	auto mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
	auto view = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : nullptr;
	sprt::Dso dbghelp("dbghelp.dll");
	using ReadStream = BOOL (WINAPI *)(void *, ULONG, void **, void **, ULONG *);
	auto readStream = dbghelp.sym<ReadStream>("MiniDumpReadDumpStream");
	auto inspect = [&](Stream type, ULONG minimum) {
		void *data = nullptr;
		ULONG size = 0;
		return readStream && view
				&& readStream(view, uint32_t(type), nullptr, &data, &size) && data && size >= minimum;
	};
	bool success = inspect(Stream::System, 56) && inspect(Stream::Exception, 168)
			&& inspect(Stream::Threads, 52) && inspect(Stream::Modules, 112)
			&& (full ? !inspect(Stream::Memory, 0) && inspect(Stream::Memory64, 32)
							&& inspect(Stream::MemoryInfo, 64)
					 : inspect(Stream::Memory, 20));
	if (view) { UnmapViewOfFile(view); }
	if (mapping) { CloseHandle(mapping); }
	CloseHandle(file);
	return success;
}

bool wineStreams(Buffer &bytes, bool full) {
	sprt::Dso dbghelp("dbghelp.dll");
	// On AMD64 the SDK WINAPI calling convention is the native Windows ABI.
	using ReadStream = int (*)(void *, unsigned long, void **, void **, unsigned long *);
	auto readStream = dbghelp.sym<ReadStream>("MiniDumpReadDumpStream");
	if (!readStream) {
		return false;
	}

	void *data = nullptr;
	unsigned long size = 0;
	auto read = [&](Stream stream, size_t expected) -> const uint8_t * {
		if (!readStream(bytes.data(), uint32_t(stream), nullptr, &data, &size)
				|| size != expected) {
			return nullptr;
		}
		return static_cast<const uint8_t *>(data);
	};
	auto exception = read(Stream::Exception, 168);
	auto module = read(Stream::Modules, 112);
	auto thread = read(Stream::Threads, 52);
	auto memory = read(Stream::Memory, 20);
	if (!exception || !module || !thread || (full ? memory != nullptr : memory == nullptr)) {
		return false;
	}
	auto ctx = bytes.data() + get32(exception + 164);
	if (full) {
		auto wide = read(Stream::Memory64, 48);
		if (!wide || get32(wide) != 2
				|| (get32(wide + 32) != uint32_t(Heap) || get32(wide + 36) != uint32_t(Heap >> 32))
				|| bytes[get32(wide + 8) + 64] != Marker) {
			return false;
		}
	}
	return get32(exception) == ThreadId && get32(exception + 8) == 0xc000'0005
			&& get32(ctx + 248) == Image + 0x120 && get32(ctx + 152) == Stack + 8
			&& get32(module + 4) == Image && bytes[get32(thread + 40)] == Marker
			&& (full || get32(memory + 16) == get32(thread + 40));
}
#endif

#if SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__)
sprt::atomic<unsigned> s_macRecovery{0};

[[gnu::noinline]] uint64_t crashMacLeaf(uintptr_t address) {
	volatile uint64_t marker = 0x5aa5'7744'1234'5678;
	*reinterpret_cast<volatile uint64_t *>(address) = marker;
	return marker;
}

[[gnu::noinline]] uint64_t crashMacCaller(uintptr_t address) {
	volatile auto marker = crashMacLeaf(address);
	return marker + 1;
}

void crashMacOverflow(volatile uint64_t &counter) {
	volatile uint64_t words[512];
	words[0] = counter;
	counter = words[0] + 1;
	if (counter != UINT64_MAX) {
		crashMacOverflow(counter);
	}
	counter = words[0];
}

int crashMac(sprt::StringView mode, uintptr_t address) {
	if (mode == "exit") {
		return 0;
	}
	if (mode == "worker") {
		sprt::thread worker([&] { crashMacCaller(address); });
		worker.join();
	} else if (mode == "overflow") {
		sprt::thread worker([] {
			volatile uint64_t counter = 0;
			crashMacOverflow(counter);
		});
		worker.join();
	} else if (mode == "parallel") {
		sprt::atomic<unsigned> ready{0};
		auto fault = [&] {
			ready.fetch_add(1);
			while (ready.load() != 2) { }
			crashMacCaller(address);
		};
		sprt::thread first(fault), second(fault);
		first.join();
		second.join();
	} else if (mode == "abort") {
		__sprt_abort();
	} else if (mode == "raised") {
		__sprt_raise(__SPRT_SIGSEGV);
	} else if (mode == "recover") {
		sprt::thread observer([] {
			while (s_macRecovery.load() != 1) { }
			s_macRecovery.store(2);
		});
		__sprt_puts("ready");
		__sprt_fflush(nullptr);
		__sprt_getchar();
		return int(crashMacCaller(address));
	} else if (mode == "wide" || mode == "wait") {
		auto data = static_cast<volatile uint8_t *>(__sprt_mmap(nullptr, 65536,
				__SPRT_PROT_READ | __SPRT_PROT_WRITE, __SPRT_MAP_ANONYMOUS | __SPRT_MAP_PRIVATE,
				-1, 0));
		if (data == __SPRT_MAP_FAILED) {
			return 2;
		}
		*data = 0xa6;
		__sprt_printf("heap=0x%llx\n", (unsigned long long)uintptr_t(data));
		__sprt_fflush(nullptr);
		if (mode == "wait") {
			__sprt_getchar();
		}
		return int(crashMacCaller(address));
	} else {
		return int(crashMacCaller(address));
	}
	return 3;
}
#endif

#if SPRT_LINUX
extern "C" int prctl(int, ...);

[[gnu::noinline]]
void overflowStack(volatile uint64_t &counter) {
	volatile uint64_t page[512];
	page[0] = counter;
	counter = page[0] + 1;
	if (counter != UINT64_MAX) {
		overflowStack(counter);
	}
	counter = page[0];
}

[[gnu::noinline]]
uint64_t crashLeaf(uintptr_t address) {
	volatile uint64_t marker = 0x5aa5'7744'1234'5678;
	*reinterpret_cast<volatile uint64_t *>(address) = marker;
	return marker;
}

[[gnu::noinline]]
uint64_t crashCaller(uintptr_t address) {
	volatile auto marker = crashLeaf(address);
	return marker + 1;
}

int wideFixture(uintptr_t address, sprt::StringView mode) {
	auto nativePage = __sprt_sysconf(__SPRT_SC_PAGESIZE);
	if (nativePage <= 0) {
		return 2;
	}
	auto page = size_t(nativePage);
	auto anon = [&](size_t length) {
		return static_cast<uint8_t *>(
				__sprt_mmap(nullptr, length, __SPRT_PROT_READ | __SPRT_PROT_WRITE,
						__SPRT_MAP_PRIVATE | 0x20, -1, 0)); // Linux MAP_ANONYMOUS
	};
	bool large = mode == "wide-large";
	size_t length = large ? size_t(0x1'0000'0000) + page : page;
	if (mode == "wide-64" || mode == "wide-128" || mode == "wide-256") {
		length = size_t(__sprt_strtoul(mode.data() + 5, nullptr, 10)) * 1'024 * 1'024;
	}
	auto heap = anon(length);
	auto secret = anon(page);
	auto guard = anon(page * 2);
	auto file = __sprt_tmpfile();
	if (!file || heap == __SPRT_MAP_FAILED || secret == __SPRT_MAP_FAILED
			|| guard == __SPRT_MAP_FAILED) {
		return 2;
	}
	auto fd = __sprt_fileno(file);
	if (__sprt_ftruncate(fd, page) != 0) {
		return 2;
	}
	auto mapping =
			static_cast<uint8_t *>(__sprt_mmap(nullptr, mode == "wide-holes" ? page * 2 : page,
					__SPRT_PROT_READ | __SPRT_PROT_WRITE, __SPRT_MAP_SHARED, fd, 0));
	if (mapping == __SPRT_MAP_FAILED || __sprt_madvise(secret, page, __SPRT_MADV_DONTDUMP) != 0
			|| __sprt_mprotect(guard + page, page, __SPRT_PROT_NONE) != 0) {
		return 2;
	}
	heap[length - page] = 0xa6;
	mapping[0] = 0xc9;
	secret[0] = 0xf7;
	__sprt_printf("heap=0x%llx file=0x%llx secret=0x%llx guard=0x%llx hole=0x%llx\n",
			(unsigned long long)(uintptr_t(heap) + length - page),
			(unsigned long long)uintptr_t(mapping), (unsigned long long)uintptr_t(secret),
			(unsigned long long)(uintptr_t(guard) + page),
			(unsigned long long)(uintptr_t(mapping) + page));
	__sprt_fflush(nullptr);
	if (mode == "wide-64" || mode == "wide-128" || mode == "wide-256") {
		__sprt_getchar();
	}
	return int(crashCaller(address));
}

int captureFixture(sprt::StringView mode, int suppliedAddress) {
	auto fault = [suppliedAddress] {
		volatile uint64_t marker = 0x5aa5'7744'1234'5678;
		auto bad = reinterpret_cast<volatile uint64_t *>(uintptr_t(suppliedAddress));
		*bad = marker;
	};
	if (mode == "main" || mode == "previous" || mode == "direct") {
		fault();
	} else if (mode.starts_with("wide")) {
		return wideFixture(uintptr_t(suppliedAddress), mode);
	} else if (mode == "stack") {
		return int(crashCaller(uintptr_t(suppliedAddress)));
	} else if (mode == "worker") {
		sprt::thread worker(fault);
		worker.join();
	} else if (mode == "parallel") {
		sprt::atomic<unsigned> ready{0};
		auto concurrent = [&] {
			ready.fetch_add(1);
			while (ready.load() != 2) { }
			fault();
		};
		sprt::thread first(concurrent);
		sprt::thread second(concurrent);
		first.join();
		second.join();
	} else if (mode == "abort") {
		__sprt_abort();
	} else if (mode == "denied") {
		if (prctl(4, 0UL, 0UL, 0UL, 0UL) != 0) {
			return 2;
		}
		fault();
	} else if (mode == "overflow") {
		sprt::thread worker([] {
			volatile uint64_t counter = 0;
			overflowStack(counter);
		});
		worker.join();
	} else if (mode == "wait") {
		__sprt_puts("ready");
		__sprt_fflush(nullptr);
		while (__sprt_getchar() != -1) { }
	} else if (mode != "exit") {
		return 2;
	}
	return 0;
}

int inspectCapture(const char *path) {
	File file{__sprt_fopen(path, "rb")};
	if (!file.file) {
		return 2;
	}
	Minidump dump;
	bool parsed = dump.open({&file, readFile, fileSize(file)});
	if (parsed) {
		const auto &fault = dump.getException();
		bool marker = false;
		for (const auto &thread : dump.getThreads()) {
			if (thread.id != fault.threadId || !thread.stack.size) {
				continue;
			}
			sprt::__malloc_vector<uint8_t> stack(thread.stack.size);
			if (!dump.readMemory(thread.stack.address, stack.data(), stack.size())) {
				continue;
			}
			const uint8_t bytes[] = {0x78, 0x56, 0x34, 0x12, 0x44, 0x77, 0xa5, 0x5a};
			for (size_t i = 0; i + sizeof(bytes) <= stack.size(); ++i) {
				if (__sprt_memcmp(stack.data() + i, bytes, sizeof(bytes)) == 0) {
					marker = true;
					break;
				}
			}
		}
		__sprt_printf(
				"coverage=%u signal=%u tid=%u threads=%zu modules=%zu marker=%u pc=%llx sp=%llx\n",
				unsigned(dump.getCoverage()), fault.code, fault.threadId, dump.getThreads().size(),
				dump.getModules().size(), unsigned(marker),
				static_cast<unsigned long long>(fault.registers.pc),
				static_cast<unsigned long long>(fault.registers.sp));
	}
	__sprt_fclose(file.file);
	return parsed ? 0 : 1;
}
#endif

int checkFixtures() {
	unsigned checks = 0;
	unsigned failures = 0;
	auto check = [&](bool success, const char *name) {
		++checks;
		if (!success) {
			++failures;
			__sprt_printf("FAIL %s\n", name);
		}
	};
	for (auto arch : {Architecture::X86_64, Architecture::Arm64}) {
		for (auto coverage :
				{Coverage::Mini, Coverage::Full, Coverage::Partial, Coverage::Emergency}) {
			Buffer file;
			Minidump dump;
			check(fixture({&file, writeBuffer}, Platform::Linux, arch, coverage),
					"write Linux fixture");
			auto size = file.size();
			check(dump.open({&file, readBuffer, size}), "read Linux fixture");
			check(dump.getCoverage() == coverage && dump.getArchitecture() == arch
							&& dump.getThreads().size() == 1
							&& dump.getException().threadId == ThreadId,
					"mode, architecture and crash thread");
			sprt::StringView reason;
			if (coverage == Coverage::Partial) {
				reason = "read budget exhausted";
			} else if (coverage == Coverage::Emergency) {
				reason = "collector unavailable";
			}
			check(dump.getCoverageReason() == reason, "coverage reason");
			const auto &regs = dump.getException().registers;
			check(regs.pc == Image + 0x120 && regs.sp == Stack + 8
							&& regs.integer[0] == 0x1122'3344,
					"registers");
			check(dump.getException().parameters.size() == 2
							&& dump.getException().parameters[1] == 0x10,
					"exception parameters");
			uint8_t byte = 0;
			check(coverage == Coverage::Emergency
							? dump.getModules().empty()
							: (dump.getModules().size() == 1 && dump.getModules()[0].base == Image
									  && dump.getModules()[0].codeView.size() == 8),
					"module identity");
			check(dump.readMemory(Stack + 8, &byte, 1) == (coverage != Coverage::Emergency)
							&& (coverage == Coverage::Emergency || byte == Marker),
					"stack bytes");
			check(dump.readMemory(Heap, &byte, 1) == (coverage == Coverage::Full)
							&& (coverage != Coverage::Full || byte == Marker),
					"heap bytes");
			check(size > 8 && !dump.open({&file, readBuffer, size - 8})
							&& dump.getCoverage() == coverage,
					"reject truncation atomically");
		}
	}

	Buffer invalid;
	if (!fixture({&invalid, writeBuffer}, Platform::Linux, Architecture::X86_64, Coverage::Mini)) {
		return 1;
	}
	Minidump validation;
	auto input = DumpInput{&invalid, readBuffer, invalid.size()};
	auto type = invalid[44];
	invalid[44] = uint8_t(Stream::System);
	check(!validation.open(input), "reject duplicate standard stream");
	invalid[44] = type;
	auto rva = get32(invalid.data() + 52);
	auto rvaHigh = invalid[rva + 51];
	invalid[rva + 51] = 0xff;
	check(!validation.open(input), "reject out-of-bounds thread context");
	invalid[rva + 51] = rvaHigh;
	auto comment = 32 + (get32(invalid.data() + 8) - 1) * 12;
	invalid[comment + 3] = 0x61;
	check(validation.open(input) && validation.getCoverage() == Coverage::Unknown,
			"skip unknown stream");

#if SPRT_LINUX
	File large{__sprt_tmpfile(), true};
	if (!large.file) {
		return 1;
	}
	Minidump dump;
	check(fixture({&large, writeFile}, Platform::Linux, Architecture::X86_64, Coverage::Full, true),
			"write sparse fixture");
	auto size = fileSize(large);
	uint8_t byte = 0;
	check(size > Large && dump.open({&large, readFile, size}) && dump.readMemory(Heap, &byte, 1)
					&& byte == Marker,
			"read payload beyond 4 GiB");
	__sprt_fclose(large.file);
#endif

	Buffer win;
	check(fixture({&win, writeBuffer}, Platform::Windows, Architecture::X86_64, Coverage::Mini),
			"write Windows fixture");
	Buffer fullWindows;
	if (!fixture({&fullWindows, writeBuffer}, Platform::Windows, Architecture::X86_64,
				Coverage::Full)) {
		return 1;
	}
	auto threadsRva = get32(fullWindows.data() + 52);
	for (size_t i = 0; i < 4; ++i) { fullWindows[threadsRva + 40 + i] = 0; }
	Minidump wideStack;
	uint8_t stackMarker = 0;
	check(wideStack.open({&fullWindows, readBuffer, fullWindows.size()})
					&& wideStack.readMemory(Stack, &stackMarker, 1) && stackMarker == Marker,
			"read Windows full stack stored only in Memory64ListStream");
	for (auto arch : {Architecture::X86_64, Architecture::Arm64}) {
		Buffer android;
		Minidump dump;
		uint8_t marker = 0;
		check(fixture({&android, writeBuffer}, Platform::Android, arch, Coverage::Full)
						&& dump.open({&android, readBuffer, android.size()})
						&& dump.getPlatform() == Platform::Android
						&& dump.getArchitecture() == arch && dump.getCoverage() == Coverage::Full
						&& dump.readMemory(Heap, &marker, 1) && marker == Marker,
				"Android full fixture with wide memory");
	}
	uint8_t signature[4];
	check(readBuffer(&win, 0, signature, sizeof(signature))
					&& get32(signature) == MinidumpSignature,
			"Windows fixture signature");
#if SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
	check(wineStreams(win, false), "read Windows mini through DbgHelp");
	Buffer full;
	check(fixture({&full, writeBuffer}, Platform::Windows, Architecture::X86_64, Coverage::Full)
					&& wineStreams(full, true),
			"read Windows full through DbgHelp");
#endif
	__sprt_printf("%u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}

} // namespace

int main(int argc, const char *argv[]) {
#if SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
	if (argc == 3 && sprt::StringView(argv[1]) == "--supervise-windows") {
		return superviseWindows(argv[2]);
	}
	if (argc == 3 && sprt::StringView(argv[1]) == "--crash-windows"
			&& (sprt::StringView(argv[2]) == "collector-dead"
					|| sprt::StringView(argv[2]) == "collector-timeout")) {
		SetUnhandledExceptionFilter(verifyWindowsRecovery);
	}
#endif
#if SPRT_LINUX
	if (argc == 4 && sprt::StringView(argv[1]) == "--capture") {
		auto mode = sprt::StringView(argv[2]);
		if (mode == "previous") {
			__sprt_signal(__SPRT_SIGSEGV, +[](int) { __sprt__Exit(42); });
		} else if (mode == "direct" || mode == "reinitialize") {
			sprt::CrashConfig config;
			config.mode = sprt::CrashDumpMode::Mini;
			int code = 0;
			if (!sprt::initialize(sprt::AppConfig{}, config, code)) {
				return code;
			}
			if (mode == "direct") {
				captureFixture(mode, int(__sprt_strtol(argv[3], nullptr, 0)));
			}
			sprt::terminate();
			if (!sprt::initialize(sprt::AppConfig{}, config, code)) {
				return code;
			}
			sprt::terminate();
			return 0;
		}
	}
#endif
#if SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__)
	if (argc == 4 && sprt::StringView(argv[1]) == "--crash-macos") {
		auto mode = sprt::StringView(argv[2]);
		if (mode == "previous") {
			__sprt_signal(__SPRT_SIGSEGV, +[](int) { __sprt__Exit(42); });
		} else if (mode == "recover") {
			__sprt_signal(__SPRT_SIGSEGV, +[](int) {
				s_macRecovery.store(1);
				auto deadline = __sprt_clock_gettime_nsec_np(__SPRT_CLOCK_MONOTONIC) + 500'000'000;
				while (s_macRecovery.load() != 2
						&& __sprt_clock_gettime_nsec_np(__SPRT_CLOCK_MONOTONIC) < deadline) { }
				__sprt__Exit(s_macRecovery.load() == 2 ? 42 : 43);
			});
		}
	}
#endif
	return sp::perform_main(argc, argv, [&] {
#if SPRT_APPLE && defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__)
		if (argc == 4 && sprt::StringView(argv[1]) == "--crash-macos") {
			return crashMac(argv[2], uintptr_t(__sprt_strtoull(argv[3], nullptr, 0)));
		}
#endif
#if SPRT_LINUX
		if (argc == 4 && sprt::StringView(argv[1]) == "--capture") {
			return captureFixture(argv[2], int(__sprt_strtol(argv[3], nullptr, 0)));
		}
		if (argc == 3 && sprt::StringView(argv[1]) == "--inspect-capture") {
			return inspectCapture(argv[2]);
		}
#endif
#if SPRT_WINDOWS && __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
		if (argc == 4 && sprt::StringView(argv[1]) == "--check-windows-streams") {
			return nativeWindowsStreams(argv[3], sprt::StringView(argv[2]) == "full") ? 0 : 1;
		}
		if (argc == 3 && sprt::StringView(argv[1]) == "--crash-windows") {
			return crashWindows(argv[2]);
		}
		if (argc == 3 && sprt::StringView(argv[1]) == "--emit-native-windows") {
			return emitNativeWindows(argv[2]) ? 0 : 1;
		}
#endif
		if (argc == 6 && sprt::StringView(argv[1]) == "--emit") {
			auto platform =
					sprt::StringView(argv[2]) == "windows" ? Platform::Windows : Platform::Linux;
			auto arch = sprt::StringView(argv[3]) == "arm64" ? Architecture::Arm64
															 : Architecture::X86_64;
			auto mode = sprt::StringView(argv[4]);
			auto coverage = mode == "full" ? Coverage::Full
					: mode == "emergency"  ? Coverage::Emergency
										   : Coverage::Mini;
			File file{__sprt_fopen(argv[5], "wb")};
			if (!file.file) {
				return 1;
			}
			bool written = fixture({&file, writeFile}, platform, arch, coverage);
			return __sprt_fclose(file.file) == 0 && written ? 0 : 1;
		}
		return argc == 1 ? checkFixtures() : 2;
	});
}
