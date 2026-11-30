// SPDX-License-Identifier: MIT

#include <sprt/runtime/filesystem/lookup.h>
#include <sprt/runtime/log.h>
#include <sprt/runtime/minidump.h>
#include <sprt/cxx/atomic>
#include <sprt/cxx/initializer_list>
#include <sprt/cxx/detail/ctypes.h>
#include <sprt/wrappers/windows/windows.h>
#include <sprt/wrappers/windows/context_api.h>
#include <sprt/wrappers/windows/file_api.h>
#include <sprt/wrappers/windows/process_api.h>
#include <sprt/wrappers/windows/thread_api.h>
#include <sprt/wrappers/windows/winver.h>

namespace sprt::platform {
BOOL spawnSelf(STARTUPINFOEXW &, PROCESS_INFORMATION &, wchar_t *, bool);
}

namespace sprt::crash::windows {
namespace {

constexpr size_t PathSize = 32'768;
constexpr uint64_t MiB = 1'024 * 1'024;

struct Fault {
	Thread thread;
	uint32_t code = 0;
	uint32_t flags = 0;
	uint32_t count = 0;
	uint64_t address = 0;
	uint64_t parameters[15]{};
};

struct State {
	bool entry = false;
	bool installed = false;
	atomic<uint32_t> armed{0};
	LPTOP_LEVEL_EXCEPTION_FILTER previous = nullptr;
	atomic<uint64_t> deadline{0};
	Fault fault;
	HANDLE worker = nullptr;
	HANDLE request = nullptr;
	HANDLE finished = nullptr;
	HANDLE quit = nullptr;
	HANDLE emergency = INVALID_HANDLE_VALUE;
	wchar_t emergencyPath[PathSize]{};
	wchar_t finalPath[PathSize]{};
	OSVERSIONINFOW version{};
	CrashDumpMode mode = CrashDumpMode::Off;
	uint64_t maxBytes = 0;
	uint32_t timeoutMs = 0;
};

State s_state;

void warn(StringView message) {
	oslog::vpwarn(__SPRT_LOCATION, "crash", message);
}

Registers registers(const CONTEXT &context) {
	Registers result;
	result.pc = context.Rip;
	result.sp = context.Rsp;
	result.flags = context.EFlags;
	result.codeSegment = context.SegCs;
	result.stackSegment = context.SegSs;
	const uint64_t values[] = {context.Rax, context.Rcx, context.Rdx, context.Rbx,
		context.Rsp, context.Rbp, context.Rsi, context.Rdi, context.R8, context.R9,
		context.R10, context.R11, context.R12, context.R13, context.R14, context.R15};
	__builtin_memcpy(result.integer, values, sizeof(values));
	return result;
}

Snapshot snapshotFor(const Fault &fault, const OSVERSIONINFOW &version) {
	Snapshot snapshot;
	snapshot.platform = Platform::Windows;
	snapshot.osMajor = version.dwMajorVersion;
	snapshot.osMinor = version.dwMinorVersion;
	snapshot.osBuild = version.dwBuildNumber;
	snapshot.exception = {fault.thread.id, fault.code, fault.address,
		{fault.parameters, fault.count}, fault.flags};
	snapshot.threads = {&fault.thread, 1};
	return snapshot;
}

struct Output {
	HANDLE file;
	uint64_t limit;
};

bool write(void *data, uint64_t offset, const uint8_t *bytes, size_t size) {
	auto &output = *static_cast<Output *>(data);
	if (offset > output.limit || size > output.limit - offset || size > 0xffff'ffffu) {
		return false;
	}
	LARGE_INTEGER position;
	position.QuadPart = offset;
	DWORD written = 0;
	return SetFilePointerEx(output.file, position, nullptr, FILE_BEGIN)
			&& WriteFile(output.file, bytes, DWORD(size), &written, nullptr) && written == size;
}

bool emergency(const Fault &fault, StringView reason) {
	auto snapshot = snapshotFor(fault, s_state.version);
	snapshot.coverage = Coverage::Emergency;
	snapshot.coverageReason = reason;
	Output output{s_state.emergency, s_state.maxBytes};
	if (!writeMinidump(snapshot, {}, {&output, write}) || !FlushFileBuffers(output.file)) {
		return false;
	}
	return MoveFileExW(s_state.emergencyPath, s_state.finalPath, 0);
}

DWORD WINAPI emergencyWorker(void *) {
	HANDLE wait[] = {s_state.quit, s_state.request};
	if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
		emergency(s_state.fault, "collector unavailable");
		SetEvent(s_state.finished);
	}
	return 0;
}

void closeEmergency() {
	if (s_state.quit) {
		SetEvent(s_state.quit);
	}
	if (s_state.worker) {
		WaitForSingleObject(s_state.worker, INFINITE);
	}
	for (auto handle : {s_state.worker, s_state.request, s_state.finished, s_state.quit}) {
		if (handle) {
			CloseHandle(handle);
		}
	}
	s_state.worker = s_state.request = s_state.finished = s_state.quit = nullptr;
	CloseHandle(s_state.emergency);
	DeleteFileW(s_state.emergencyPath);
}

LONG WINAPI fatal(EXCEPTION_POINTERS *info) {
	auto previous = s_state.previous;
	uint32_t expected = 1;
	if (info && info->ContextRecord && info->ExceptionRecord
			&& s_state.armed.compare_exchange_strong(expected, 2, memory_order_acq_rel)) {
		const auto &record = *info->ExceptionRecord;
		s_state.deadline.store(GetTickCount64() + s_state.timeoutMs, memory_order_release);
		auto &fault = s_state.fault;
		fault.thread.id = GetCurrentThreadId();
		fault.thread.registers = registers(*info->ContextRecord);
		fault.code = record.ExceptionCode;
		fault.flags = record.ExceptionFlags;
		fault.address = reinterpret_cast<uintptr_t>(record.ExceptionAddress);
		fault.count = record.NumberParameters < 15 ? record.NumberParameters : 15;
		for (uint32_t i = 0; i < fault.count; ++i) {
			fault.parameters[i] = record.ExceptionInformation[i];
		}
		if (SetEvent(s_state.request)) {
			WaitForSingleObject(s_state.finished, s_state.timeoutMs);
		}
		s_state.armed.store(3, memory_order_release);
	} else if (expected == 2) {
		const auto fallback = GetTickCount64() + s_state.timeoutMs;
		while (s_state.armed.load(memory_order_acquire) == 2) {
			auto deadline = s_state.deadline.load(memory_order_acquire);
			if (GetTickCount64() >= (deadline ? deadline : fallback)) {
				break;
			}
			Sleep(1);
		}
	}
	return previous ? previous(info) : __SPRT_EXCEPTION_CONTINUE_SEARCH;
}

bool absolute(const wchar_t *path) {
	return ((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
			&& path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

bool wide(wchar_t *out, StringView path) {
	if (path.empty() || path.size() >= PathSize) {
		return false;
	}
	auto length = MultiByteToWideChar(65001, 8, path.data(), int(path.size()), out, PathSize - 1);
	if (!length) {
		return false;
	}
	out[length] = 0;
	return absolute(out);
}

uint64_t numeric(const wchar_t *key, uint64_t fallback, uint64_t low, uint64_t high) {
	wchar_t value[32]{};
	auto length = GetEnvironmentVariableW(key, value, 32);
	if (!length) {
		return fallback;
	}
	uint64_t result = 0;
	if (length < 32) {
		for (DWORD i = 0; i < length; ++i) {
			unsigned digit = unsigned(value[i] - L'0');
			if (digit > 9 || result > (high - digit) / 10) {
				result = 0;
				break;
			}
			result = result * 10 + digit;
		}
	}
	if (result >= low && result <= high) {
		return result;
	}
	warn("Invalid crash dump budget");
	return fallback;
}

void append(wchar_t *&end, const wchar_t *text) {
	while (*text) {
		*end++ = *text++;
	}
	*end = 0;
}

void appendHex(wchar_t *&end, uint64_t value) {
	for (int shift = 60; shift >= 0; shift -= 4) {
		*end++ = L"0123456789abcdef"[(value >> shift) & 15];
	}
	*end = 0;
}

bool preparePaths(const CrashConfig &config) {
	wchar_t directory[PathSize]{};
	auto length = GetEnvironmentVariableW(L"SPRT_CRASH_DUMP_DIR", directory, PathSize);
	if (length && (length >= PathSize || !absolute(directory))) {
		warn("Invalid SPRT_CRASH_DUMP_DIR");
		directory[0] = 0;
	}
	if (!directory[0] && !config.directory.empty() && !wide(directory, config.directory)) {
		return false;
	}
	if (!directory[0]) {
		using namespace filesystem;
		enumeratePaths(LocationCategory::AppData, LookupFlags::Writable,
				[&](const LocationInfo &location, StringView) {
			return location.interface != getDefaultInterface() || !wide(directory, location.path);
		});
		if (!directory[0] || !absolute(directory)) {
			return false;
		}
		auto end = directory;
		while (*end) {
			if (end - directory > 2 && (*end == L'\\' || *end == L'/')) {
				auto slash = *end;
				*end = 0;
				CreateDirectoryW(directory, nullptr);
				*end = slash;
			}
			++end;
		}
		if (end - directory >= PathSize - 64) {
			return false;
		}
		CreateDirectoryW(directory, nullptr);
		append(end, L"\\crash-dumps");
		CreateDirectoryW(directory, nullptr);
	}
	auto end = s_state.emergencyPath;
	append(end, directory);
	if (end - s_state.emergencyPath >= PathSize - 64) {
		return false;
	}
	append(end, L"\\sprt-crash-");
	appendHex(end, GetCurrentProcessId());
	append(end, L"-");
	LARGE_INTEGER ticks{};
	QueryPerformanceCounter(&ticks);
	appendHex(end, uint64_t(ticks.QuadPart));
	auto final = s_state.finalPath;
	append(final, s_state.emergencyPath);
	append(final, L".dmp");
	append(end, L".emergency.part");
	s_state.emergency = CreateFileW(s_state.emergencyPath, GENERIC_WRITE | _DELETE,
			FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	return s_state.emergency != INVALID_HANDLE_VALUE;
}

} // namespace

void setEntry(bool valid) {
	s_state.entry = valid;
}

int runCollector(int, const char *const []) {
	return 2;
}

void initialize(const CrashConfig &config) {
	if (s_state.installed) {
		return;
	}
	auto mode = config.mode;
	wchar_t value[8]{};
	auto length = GetEnvironmentVariableW(L"SPRT_CRASH_DUMP_MODE", value, 8);
	if (length) {
		StringViewBase<wchar_t> text(value, length < 8 ? length : 0);
		if (text == L"off") {
			mode = CrashDumpMode::Off;
		} else if (text == L"mini") {
			mode = CrashDumpMode::Mini;
		} else if (text == L"full") {
			mode = CrashDumpMode::Full;
		} else {
			warn("Invalid SPRT_CRASH_DUMP_MODE");
		}
	}
	if (mode == CrashDumpMode::Off) {
		return;
	}
	s_state.mode = mode;
	s_state.maxBytes = numeric(L"SPRT_CRASH_DUMP_MAX_BYTES",
			config.maxBytes >= 4096 && config.maxBytes <= 0x7fff'ffff'ffff'ffffull ? config.maxBytes
					: (mode == CrashDumpMode::Full ? 512 : 8) * MiB,
			4096, 0x7fff'ffff'ffff'ffffull);
	s_state.timeoutMs = uint32_t(numeric(L"SPRT_CRASH_DUMP_TIMEOUT_MS",
			config.timeoutMs >= 50 && config.timeoutMs <= 60'000 ? config.timeoutMs
					: mode == CrashDumpMode::Full ? 10'000 : 2'000,
			50, 60'000));
	if (!preparePaths(config)) {
		warn("Cannot prepare private crash dump file");
		return;
	}
	s_state.version.dwOSVersionInfoSize = sizeof(s_state.version);
	GetVersionExW(&s_state.version);
	s_state.request = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	s_state.finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	s_state.quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (s_state.request && s_state.finished && s_state.quit) {
		s_state.worker = CreateThread(nullptr, 0, emergencyWorker, nullptr, 0, nullptr);
	}
	if (!s_state.worker) {
		warn("Cannot start emergency crash dump worker");
		closeEmergency();
		return;
	}
	s_state.deadline.store(0, memory_order_relaxed);
	setThreadStacksEnabled(true);
	registerCrashThread();
	s_state.armed.store(1, memory_order_release);
	s_state.previous = SetUnhandledExceptionFilter(fatal);
	s_state.installed = true;
}

void terminate() {
	if (!s_state.installed) {
		return;
	}
	auto state = s_state.armed.load(memory_order_acquire);
	do {
		if (state == 2) {
			Sleep(1);
			state = s_state.armed.load(memory_order_acquire);
		}
	} while (state == 2 || !s_state.armed.compare_exchange_weak(state, 0, memory_order_acq_rel));
	SetUnhandledExceptionFilter(s_state.previous);
	setThreadStacksEnabled(false);
	closeEmergency();
	s_state.installed = false;
}

} // namespace sprt::crash::windows
