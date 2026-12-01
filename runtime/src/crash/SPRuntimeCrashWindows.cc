// SPDX-License-Identifier: MIT

#include <sprt/runtime/filesystem/lookup.h>
#include <sprt/runtime/log.h>
#include <sprt/runtime/minidump.h>
#include <sprt/c/__sprt_stdio.h>
#include <sprt/cxx/atomic>
#include <sprt/cxx/algorithm>
#include <sprt/cxx/initializer_list>
#include <sprt/cxx/vector>
#include <sprt/cxx/detail/ctypes.h>
#include <sprt/wrappers/windows/windows.h>
#include <sprt/wrappers/windows/context_api.h>
#include <sprt/wrappers/windows/file_api.h>
#include <sprt/wrappers/windows/process_api.h>
#include <sprt/wrappers/windows/thread_api.h>
#include <sprt/wrappers/windows/winver.h>
#include <sprt/wrappers/windows/tlhelp32.h>
#include <sprt/wrappers/windows/dl_api.h>
#include <sprt/wrappers/windows/security_api.h>

namespace sprt::platform {
BOOL spawnSelf(STARTUPINFOEXW &, PROCESS_INFORMATION &, wchar_t *, bool);
}

namespace sprt::crash::windows {
namespace {

constexpr size_t PathSize = 32'768;
constexpr uint64_t MiB = 1'024 * 1'024;

static_assert(sizeof(CONTEXT) == contextSize(Architecture::X86_64));
static_assert(__builtin_offsetof(CONTEXT, Rip) == 248);

BytesView nativeContext(const CONTEXT &context) {
	return {reinterpret_cast<const uint8_t *>(&context), sizeof(context)};
}

struct Fault {
	Thread thread;
	CONTEXT context{};
	uint32_t timestamp = 0;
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
	atomic<LPTOP_LEVEL_EXCEPTION_FILTER> previous{nullptr};
	atomic<uint64_t> deadline{0};
	Fault fault;
	HANDLE worker = nullptr;
	DWORD workerId = 0;
	HANDLE request = nullptr;
	HANDLE finished = nullptr;
	HANDLE quit = nullptr;
	HANDLE emergency = INVALID_HANDLE_VALUE;
	wchar_t emergencyPath[PathSize]{};
	wchar_t finalPath[PathSize]{};
	OSVERSIONINFOW version{};
	PSECURITY_DESCRIPTOR security = nullptr;
	wchar_t packageSid[256]{};
	CrashDumpMode mode = CrashDumpMode::Off;
	uint64_t maxBytes = 0;
	uint32_t timeoutMs = 0;
};

State s_state;

void warn(StringView message) { oslog::vpwarn(__SPRT_LOCATION, "crash", message); }

Registers registers(const CONTEXT &context) {
	Registers result;
	result.pc = context.Rip;
	result.sp = context.Rsp;
	result.flags = context.EFlags;
	result.codeSegment = context.SegCs;
	result.stackSegment = context.SegSs;
	const uint64_t values[] = {context.Rax, context.Rcx, context.Rdx, context.Rbx, context.Rsp,
		context.Rbp, context.Rsi, context.Rdi, context.R8, context.R9, context.R10, context.R11,
		context.R12, context.R13, context.R14, context.R15};
	__builtin_memcpy(result.integer, values, sizeof(values));
	return result;
}

Snapshot snapshotFor(const Fault &fault, const OSVERSIONINFOW &version) {
	Snapshot snapshot;
	snapshot.platform = Platform::Windows;
	snapshot.timestamp = fault.timestamp;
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
	auto thread = fault.thread;
	thread.nativeContext = nativeContext(fault.context);
	snapshot.threads = {&thread, 1};
	snapshot.coverage = Coverage::Emergency;
	snapshot.coverageReason = reason;
	Output output{s_state.emergency, s_state.maxBytes};
	if (!writeMinidump(snapshot, {}, {&output, write}) || !FlushFileBuffers(output.file)) {
		return false;
	}
	return MoveFileExW(s_state.emergencyPath, s_state.finalPath, 0);
}

bool requestCapture(const Fault &, uint64_t);

DWORD WINAPI emergencyWorker(void *) {
	HANDLE wait[] = {s_state.quit, s_state.request};
	if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
		auto deadline = s_state.deadline.load(memory_order_acquire);
		auto reserve = sprt::min<uint32_t>(s_state.timeoutMs / 2, 150);
		if (!requestCapture(s_state.fault, deadline - reserve)) {
			emergency(s_state.fault, "collector unavailable, failed or timed out");
		} else {
			DeleteFileW(s_state.emergencyPath);
		}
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
	auto previous = s_state.previous.load(memory_order_acquire);
	uint32_t expected = 1;
	if (info && info->ContextRecord && info->ExceptionRecord
			&& s_state.armed.compare_exchange_strong(expected, 2, memory_order_acq_rel)) {
		const auto &record = *info->ExceptionRecord;
		s_state.deadline.store(GetTickCount64() + s_state.timeoutMs, memory_order_release);
		auto &fault = s_state.fault;
		fault.thread.id = GetCurrentThreadId();
		fault.context = *info->ContextRecord;
		fault.context.ContextFlags &= CONTEXT_ALL;
		fault.thread.registers = registers(fault.context);
		FILETIME utc{};
		GetSystemTimeAsFileTime(&utc);
		auto seconds = ((uint64_t(utc.dwHighDateTime) << 32) | utc.dwLowDateTime) / 10'000'000;
		fault.timestamp = seconds >= 11'644'473'600 ? uint32_t(seconds - 11'644'473'600) : 0;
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
	char native[PathSize];
	if (path.starts_with('/')) {
		auto size = __sprt_fpath_to_native(path.data(), path.size(), native, sizeof(native));
		if (!size || size >= sizeof(native)) {
			return false;
		}
		path = StringView(native, size);
	}
	auto length = MultiByteToWideChar(65'001, 8, path.data(), int(path.size()), out, PathSize - 1);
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
	while (*text) { *end++ = *text++; }
	*end = 0;
}

void appendHex(wchar_t *&end, uint64_t value) {
	for (int shift = 60; shift >= 0; shift -= 4) {
		*end++ = L"0123456789abcdef"[(value >> shift) & 15];
	}
	*end = 0;
}

bool containerSid(HANDLE token, LPWSTR &sid) {
	DWORD size = 0, restricted = 0;
	if (!GetTokenInformation(token, TokenIsAppContainer, &restricted, sizeof(restricted), &size)) {
		return false;
	}
	if (!restricted) {
		return true;
	}
	alignas(void *) uint8_t storage[256]{};
	return GetTokenInformation(token, TokenAppContainerSid, storage, sizeof(storage), &size)
			&& ConvertSidToStringSidW(
					reinterpret_cast<TOKEN_APPCONTAINER_INFORMATION *>(storage)->TokenAppContainer,
					&sid);
}

bool privateSecurity() {
	auto library = LoadLibraryW(L"advapi32.dll");
	if (!library) {
		return false;
	}
	using Convert = BOOL(WINAPI *)(LPCWSTR, DWORD, PSECURITY_DESCRIPTOR *, PULONG);
	auto convert = reinterpret_cast<Convert>(
			GetProcAddress(library, "ConvertStringSecurityDescriptorToSecurityDescriptorW"));
	HANDLE token = nullptr;
	LPWSTR owner = nullptr, container = nullptr;
	alignas(void *) uint8_t user[256]{};
	DWORD size = 0;
	s_state.packageSid[0] = 0;
	bool ok = convert && OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)
			&& GetTokenInformation(token, TokenUser, user, sizeof(user), &size)
			&& ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user)->User.Sid, &owner)
			&& containerSid(token, container);
	if (ok) {
		wchar_t sddl[512]{};
		auto end = sddl;
		append(end, L"D:P(A;;FA;;;SY)(A;;FA;;;");
		append(end, owner);
		append(end, L")");
		if (container) {
			auto sid = s_state.packageSid;
			append(sid, container);
			append(end, L"(A;;FA;;;");
			append(end, container);
			append(end, L")S:(ML;;NW;;;LW)");
		}
		ok = convert(sddl, 1, &s_state.security, nullptr);
	}
	if (container) {
		LocalFree(container);
	}
	if (owner) {
		LocalFree(owner);
	}
	if (token) {
		CloseHandle(token);
	}
	FreeLibrary(library);
	return ok;
}

uint64_t timeValue(FILETIME time) {
	return (uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

bool dumpName(const wchar_t *name) {
	StringViewBase<wchar_t> text(name);
	if (text.size() < 44 || text.sub(0, 11) != L"sprt-crash-" || text[27] != L'-') {
		return false;
	}
	for (size_t i = 11; i < 44; ++i) {
		auto c = text[i];
		if (i != 27 && !(c >= L'0' && c <= L'9') && !(c >= L'a' && c <= L'f')) {
			return false;
		}
	}
	auto suffix = text.sub(44);
	return suffix == L".dmp" || suffix == L".part" || suffix == L".emergency.part";
}

bool hasStamp(HANDLE file) {
	auto read = [file](uint64_t offset, void *value, DWORD length) {
		LARGE_INTEGER position{};
		position.QuadPart = offset;
		DWORD read = 0;
		return SetFilePointerEx(file, position, nullptr, FILE_BEGIN)
				&& ReadFile(file, value, length, &read, nullptr) && read == length;
	};
	uint32_t header[8];
	if (!read(0, header, sizeof(header)) || header[0] != MinidumpSignature || header[2] > 64) {
		return false;
	}
	for (uint32_t i = 0; i < header[2]; ++i) {
		uint32_t entry[3];
		if (!read(uint64_t(header[3]) + 12 * i, entry, sizeof(entry))) {
			return false;
		}
		if (entry[0] == uint32_t(Stream::Comment) && entry[1] >= MinidumpComment.size()) {
			char stamp[MinidumpComment.size()];
			return read(entry[2], stamp, sizeof(stamp))
					&& StringView(stamp, sizeof(stamp)) == MinidumpComment;
		}
	}
	return false;
}

void prune(wchar_t *directory, wchar_t *end) {
	if (end - directory > PathSize - 261) {
		return;
	}
	auto pattern = end;
	append(pattern, L"\\sprt-crash-*");
	WIN32_FIND_DATAW entry{};
	auto find = FindFirstFileW(directory, &entry);
	if (find == INVALID_HANDLE_VALUE) {
		*end = 0;
		return;
	}
	__malloc_vector<WIN32_FIND_DATAW> files;
	FILETIME now{};
	GetSystemTimeAsFileTime(&now);
	constexpr uint64_t week = 7ull * 24 * 60 * 60 * 10'000'000;
	const auto time = timeValue(now);
	auto cutoff = time > week ? time - week : 0;
	auto size = [](const WIN32_FIND_DATAW &item) {
		return (uint64_t(item.nFileSizeHigh) << 32) | item.nFileSizeLow;
	};
	auto open = [&](const WIN32_FIND_DATAW &item, bool dump) {
		auto path = end;
		append(path, L"\\");
		append(path, item.cFileName);
		auto handle = CreateFileW(directory, GENERIC_READ | _DELETE, FILE_SHARE_READ, nullptr,
				OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
		if (handle != INVALID_HANDLE_VALUE) {
			BY_HANDLE_FILE_INFORMATION info{};
			if (GetFileInformationByHandle(handle, &info) && info.nNumberOfLinks == 1
					&& !(info.dwFileAttributes
							& (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
					&& timeValue(info.ftLastWriteTime) == timeValue(item.ftLastWriteTime)
					&& (!dump || hasStamp(handle))) {
				return handle;
			}
			CloseHandle(handle);
		}
		return INVALID_HANDLE_VALUE;
	};
	auto remove = [](HANDLE handle) {
		FILE_DISPOSITION_INFO info{TRUE};
		auto removed = SetFileInformationByHandle(handle, FileDispositionInfo, &info, sizeof(info));
		CloseHandle(handle);
		return removed;
	};
	uint64_t total = 0;
	do {
		if (!dumpName(entry.cFileName)
				|| (entry.dwFileAttributes
						& (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
			continue;
		}
		auto dump = StringViewBase<wchar_t>(entry.cFileName).sub(44) == L".dmp";
		auto old = timeValue(entry.ftLastWriteTime) < cutoff;
		if (!dump && !old) {
			continue;
		}
		auto handle = open(entry, dump);
		if (handle == INVALID_HANDLE_VALUE) {
			continue;
		}
		if (old) {
			remove(handle);
		} else {
			CloseHandle(handle);
			auto bytes = size(entry);
			total = bytes > ~uint64_t(0) - total ? ~uint64_t(0) : total + bytes;
			files.emplace_back(entry);
		}
	} while (files.size() < 4'096 && FindNextFileW(find, &entry));
	FindClose(find);
	sprt::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
		return timeValue(a.ftLastWriteTime) < timeValue(b.ftLastWriteTime);
	});
	for (size_t i = 0; i + 1 < files.size() && total > 2'048 * MiB; ++i) {
		auto handle = open(files[i], true);
		if (handle != INVALID_HANDLE_VALUE && remove(handle)) {
			total -= size(files[i]);
		}
	}
	*end = 0;
}

bool preparePaths(const CrashConfig &config) {
	SECURITY_ATTRIBUTES security{sizeof(security), s_state.security, FALSE};
	wchar_t directory[PathSize]{};
	auto length = GetEnvironmentVariableW(L"SPRT_CRASH_DUMP_DIR", directory, PathSize);
	if (length && (length >= PathSize || !absolute(directory))) {
		warn("Invalid SPRT_CRASH_DUMP_DIR");
		directory[0] = 0;
	}
	if (!directory[0] && !config.directory.empty() && !wide(directory, config.directory)) {
		return false;
	}
	auto useDefault = directory[0] == 0;
	wchar_t *defaultEnd = nullptr;
	if (useDefault) {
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
		CreateDirectoryW(directory, &security);
		defaultEnd = end;
	}
	auto attributes = GetFileAttributesW(directory);
	if (attributes == DWORD(-1) || !(attributes & FILE_ATTRIBUTE_DIRECTORY)
			|| (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
		return false;
	}
	if (defaultEnd) {
		prune(directory, defaultEnd);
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
			FILE_SHARE_DELETE, &security, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	return s_state.emergency != INVALID_HANDLE_VALUE;
}

#include "SPRuntimeCrashCollector-windows.cc"

} // namespace

void setEntry(bool valid) { s_state.entry = valid; }

int runCollector(int argc, const char *const argv[]) { return service(argc, argv); }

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
			config.maxBytes >= 4'096 && config.maxBytes <= 0x7fff'ffff'ffff'ffffull
					? config.maxBytes
					: (mode == CrashDumpMode::Full ? 512 : 8) * MiB,
			4'096, 0x7fff'ffff'ffff'ffffull);
	s_state.timeoutMs = uint32_t(numeric(L"SPRT_CRASH_DUMP_TIMEOUT_MS",
			config.timeoutMs >= 50 && config.timeoutMs <= 60'000 ? config.timeoutMs
					: mode == CrashDumpMode::Full				 ? 10'000
																 : 2'000,
			50, 60'000));
	if (!privateSecurity() || !preparePaths(config)) {
		if (s_state.security) {
			LocalFree(s_state.security);
		}
		s_state.security = nullptr;
		warn("Cannot prepare private crash dump file");
		return;
	}
	s_state.version.dwOSVersionInfoSize = sizeof(s_state.version);
	using Version = LONG(WINAPI *)(OSVERSIONINFOW *);
	auto version = reinterpret_cast<Version>(
			GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
	if (!version || version(&s_state.version) != 0) {
		GetVersionExW(&s_state.version);
	}
	s_state.request = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	s_state.finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	s_state.quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (s_state.request && s_state.finished && s_state.quit) {
		s_state.worker = CreateThread(nullptr, 0, emergencyWorker, nullptr, 0, &s_state.workerId);
	}
	if (!s_state.worker) {
		warn("Cannot start emergency crash dump worker");
		closeEmergency();
		LocalFree(s_state.security);
		s_state.security = nullptr;
		return;
	}
	if (!s_state.entry || !launchCollector()) {
		closeCollector();
		warn("Windows crash dump collector unavailable; using emergency capture");
	}
	LocalFree(s_state.security);
	s_state.security = nullptr;
	s_state.deadline.store(0, memory_order_relaxed);
	setThreadStacksEnabled(true);
	registerCrashThread();
	s_state.armed.store(1, memory_order_release);
	s_state.previous.store(SetUnhandledExceptionFilter(fatal), memory_order_release);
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
	SetUnhandledExceptionFilter(s_state.previous.load(memory_order_acquire));
	setThreadStacksEnabled(false);
	closeEmergency();
	closeCollector();
	s_state.installed = false;
}

} // namespace sprt::crash::windows
