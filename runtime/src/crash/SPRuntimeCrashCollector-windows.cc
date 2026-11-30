// SPDX-License-Identifier: MIT

constexpr uint32_t Protocol = 0x5350'0401;
constexpr size_t MaxThreads = 256;
constexpr size_t MaxRegions = 16'384;
constexpr size_t MaxRanges = 4'096;
constexpr size_t ChunkSize = 64 * 1'024;

enum ChannelHandle {
	Mapping,
	Parent,
	Frozen,
	Done,
	Ready,
	Dump,
	HandleCount
};

struct Channel {
	uint32_t protocol;
	DWORD parent;
	uint64_t cookie;
	uint64_t deadline;
	uint64_t maxBytes;
	bool full;
	bool incomplete;
	bool written;
	uint32_t count;
	OSVERSIONINFOW version;
	wchar_t packageSid[256];
	Fault fault;
	Thread threads[MaxThreads];
	CONTEXT contexts[MaxThreads];
};

struct Collector {
	HANDLE handles[HandleCount]{};
	HANDLE process = nullptr;
	HANDLE controller = nullptr;
	HANDLE quit = nullptr;
	HANDLE request = nullptr;
	HANDLE released = nullptr;
	bool success = false;
	Channel *channel = nullptr;
	wchar_t path[PathSize]{};
};

Collector s_collector;

DWORD remaining(uint64_t deadline) {
	auto now = GetTickCount64();
	return deadline > now ? DWORD(deadline - now) : 0;
}

bool readProcess(void *data, uint64_t address, uint8_t *bytes, size_t size) {
	SIZE_T read = 0;
	return ReadProcessMemory(data, reinterpret_cast<void *>(address), bytes, size, &read)
			&& read == size;
}

bool readable(const MEMORY_BASIC_INFORMATION &region) {
	if (region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD)) {
		return false;
	}
	switch (region.Protect & 0xff) {
	case PAGE_READONLY:
	case PAGE_READWRITE:
	case PAGE_WRITECOPY:
	case PAGE_EXECUTE_READ:
	case PAGE_EXECUTE_READWRITE:
	case PAGE_EXECUTE_WRITECOPY: return true;
	default: return false;
	}
}

MemoryRange stackRange(HANDLE parent, uint64_t sp) {
	MEMORY_BASIC_INFORMATION region{};
	if (!VirtualQueryEx(parent, reinterpret_cast<void *>(sp), &region, sizeof(region))
			|| !readable(region)) {
		return {};
	}
	auto end = reinterpret_cast<uintptr_t>(region.BaseAddress) + region.RegionSize;
	return {sp, sprt::min<uint64_t>(ChunkSize, end - sp)};
}

DWORD WINAPI controller(void *) {
	auto &state = s_collector;
	HANDLE initial[] = {state.quit, state.request, state.process};
	if (WaitForMultipleObjects(3, initial, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
		return 0;
	}

	auto &channel = *state.channel;
	const auto current = GetCurrentThreadId();
	using Owner = DWORD(WINAPI *)(HANDLE);
	auto owner = reinterpret_cast<Owner>(
			GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetProcessIdOfThread"));
	HANDLE stopped[MaxThreads]{};
	size_t stoppedCount = 0;
	channel.threads[0] = channel.fault.thread;
	channel.contexts[0] = channel.fault.context;
	channel.count = 1;
	auto list = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	THREADENTRY32 item{};
	item.dwSize = sizeof(item);
	if (owner && list != INVALID_HANDLE_VALUE && Thread32First(list, &item)) {
		do {
			auto id = item.th32ThreadID;
			if (item.th32OwnerProcessID != channel.parent || id == current
					|| id == channel.fault.thread.id || id == s_state.workerId) {
				continue;
			}
			if (stoppedCount == MaxThreads - 1 || !remaining(channel.deadline)) {
				channel.incomplete = true;
				break;
			}
			auto handle = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME
							| THREAD_QUERY_LIMITED_INFORMATION,
					FALSE, id);
			if (!handle || owner(handle) != channel.parent || SuspendThread(handle) == DWORD(-1)) {
				if (handle) {
					CloseHandle(handle);
				}
				channel.incomplete = true;
				continue;
			}
			stopped[stoppedCount++] = handle;
			CONTEXT context{};
			context.ContextFlags = CONTEXT_ALL;
			if (GetThreadContext(handle, &context)) {
				auto index = channel.count++;
				channel.threads[index] = {id, registers(context), {}, {}};
				channel.contexts[index] = context;
			} else {
				channel.incomplete = true;
			}
		} while (Thread32Next(list, &item));
	} else {
		channel.incomplete = true;
	}
	if (list != INVALID_HANDLE_VALUE) {
		CloseHandle(list);
	}

	SetEvent(state.handles[Frozen]);
	HANDLE finished[] = {state.handles[Done], state.process, state.quit};
	auto result = WaitForMultipleObjects(3, finished, FALSE, remaining(channel.deadline));
	for (size_t i = stoppedCount; i > 0; --i) {
		ResumeThread(stopped[i - 1]);
		CloseHandle(stopped[i - 1]);
	}
	if (result != WAIT_OBJECT_0) {
		TerminateProcess(state.process, 2);
	}
	state.success = result == WAIT_OBJECT_0 && channel.written;
	SetEvent(state.released);
	return 0;
}

struct ModuleStorage {
	Module module;
	char16_t name[260]{};
	uint8_t codeView[1'024]{};
};

void readModule(HANDLE parent, const MODULEENTRY32W &entry, ModuleStorage &storage) {
	auto &module = storage.module;
	module.base = reinterpret_cast<uintptr_t>(entry.modBaseAddr);
	module.size = entry.modBaseSize;
	size_t length = 0;
	while (length < sizeof(entry.szExePath) / sizeof(entry.szExePath[0])
			&& entry.szExePath[length]) {
		storage.name[length] = entry.szExePath[length];
		++length;
	}
	module.name = {storage.name, length};

	auto readAt = [&](uint64_t offset, void *data, size_t size) {
		return offset <= module.size && size <= module.size - offset
				&& readProcess(parent, module.base + offset, static_cast<uint8_t *>(data), size);
	};
	IMAGE_DOS_HEADER dos{};
	IMAGE_NT_HEADERS64 pe{};
	if (!readAt(0, &dos, sizeof(dos)) || dos.e_magic != 0x5a4d || dos.e_lfanew < 0
			|| !readAt(dos.e_lfanew, &pe, sizeof(pe)) || pe.Signature != 0x4550
			|| pe.OptionalHeader.Magic != 0x20b
			|| pe.OptionalHeader.NumberOfRvaAndSizes <= __SPRT_IMAGE_DIRECTORY_ENTRY_DEBUG) {
		return;
	}
	module.timestamp = pe.FileHeader.TimeDateStamp;
	const auto &debug = pe.OptionalHeader.DataDirectory[__SPRT_IMAGE_DIRECTORY_ENTRY_DEBUG];
	for (size_t i = 0; i < sprt::min<size_t>(debug.Size / 28, 64); ++i) {
		uint32_t fields[7];
		if (!readAt(uint64_t(debug.VirtualAddress) + 28 * i, fields, sizeof(fields))) {
			break;
		}
		if (fields[3] == 2 && fields[4] >= 25 && fields[4] <= sizeof(storage.codeView)
				&& readAt(fields[5], storage.codeView, fields[4])
				&& __builtin_memcmp(storage.codeView, "RSDS", 4) == 0) {
			module.codeView = {storage.codeView, fields[4]};
			break;
		}
	}
}

struct Workspace {
	ModuleStorage moduleStorage[512];
	Module modules[512];
	MemoryRegion regions[MaxRegions];
	MemoryRange ranges[MaxRanges];
	uint8_t bytes[ChunkSize];
};

bool resetOutput(Output &output) {
	LARGE_INTEGER zero{};
	return SetFilePointerEx(output.file, zero, nullptr, FILE_BEGIN) && SetEndOfFile(output.file);
}

bool writeFull(HANDLE parent, Channel &channel, Snapshot snapshot, Workspace &work, Output &out) {
	SYSTEM_INFO system{};
	GetSystemInfo(&system);
	auto address = reinterpret_cast<uintptr_t>(system.lpMinimumApplicationAddress);
	auto end = reinterpret_cast<uintptr_t>(system.lpMaximumApplicationAddress);
	size_t count = 0;
	bool partial = channel.incomplete;
	for (; address <= end && count < MaxRegions && remaining(channel.deadline);) {
		MEMORY_BASIC_INFORMATION item{};
		if (!VirtualQueryEx(parent, reinterpret_cast<void *>(address), &item, sizeof(item))
				|| !item.RegionSize) {
			break;
		}
		auto base = reinterpret_cast<uintptr_t>(item.BaseAddress);
		work.regions[count++] = {{base, item.RegionSize}, item.Protect, item.State, item.Type,
			reinterpret_cast<uintptr_t>(item.AllocationBase), item.AllocationProtect};
		address = base + item.RegionSize;
	}
	partial |= address <= end;
	snapshot.regions = {work.regions, count};
	snapshot.coverage = Coverage::Partial;
	// Reserve the longest diagnostic so the final prefix always fits.
	snapshot.coverageReason = "full: incomplete map, thread, memory or budget coverage";
	auto payload = measureMinidumpPrefix(snapshot, MaxRanges);
	if (!payload || payload >= out.limit) {
		return false;
	}
	uint64_t offset = payload;
	size_t ranges = 0;
	bool exhausted = false;
	for (size_t i = 0; i < count && !exhausted; ++i) {
		const auto &region = work.regions[i];
		MEMORY_BASIC_INFORMATION item{};
		item.State = region.state;
		item.Protect = region.protection;
		if (!readable(item)) {
			continue;
		}
		auto start = region.range.address;
		auto left = region.range.size;
		while (left) {
			auto size = size_t(sprt::min<uint64_t>(ChunkSize, sprt::min(left, out.limit - offset)));
			if (!size || !remaining(channel.deadline) || ranges == MaxRanges) {
				partial = exhausted = true;
				break;
			}
			if (!readProcess(parent, start, work.bytes, size)) {
				size = sprt::min<size_t>(size, system.dwPageSize);
				if (!readProcess(parent, start, work.bytes, size)) {
					partial = true;
					start += size;
					left -= size;
					continue;
				}
			}
			if (!write(&out, offset, work.bytes, size)) {
				return false;
			}
			if (ranges && work.ranges[ranges - 1].address + work.ranges[ranges - 1].size == start) {
				work.ranges[ranges - 1].size += size;
			} else {
				work.ranges[ranges++] = {start, size};
			}
			start += size;
			left -= size;
			offset += size;
		}
	}
	if (!ranges) {
		return false;
	}
	if (!partial) {
		snapshot.coverage = Coverage::Full;
		snapshot.coverageReason = {};
	}
	snapshot.memory = {work.ranges, ranges};
	return finishMinidump(snapshot, {parent, readProcess}, {&out, write}, payload);
}

bool writeMini(HANDLE parent, Channel &channel, Snapshot snapshot, Output &out) {
	snapshot.coverage = channel.full || channel.incomplete ? Coverage::Partial : Coverage::Mini;
	snapshot.coverageReason = channel.full ? "full: mini fallback"
			: channel.incomplete		   ? "incomplete thread, module or stack coverage"
										   : "";
	auto size = measureMinidumpPrefix(snapshot, 0);
	if (size > out.limit) {
		snapshot.coverage = Coverage::Partial;
		snapshot.coverageReason = channel.full ? "full: mini fallback with limited stacks"
											   : "mini: stack data limited by file budget";
		size = measureMinidumpPrefix(snapshot, 0);
		for (size_t i = channel.count; i > 0 && size > out.limit; --i) {
			auto &stack = channel.threads[i - 1].stack;
			auto discard = sprt::min<uint64_t>(stack.size, (size - out.limit + 3) & ~uint64_t(3));
			stack.size -= discard;
			size -= discard;
		}
	}
	return size && writeMinidump(snapshot, {parent, readProcess}, {&out, write});
}

bool collect(HANDLE parent, Channel &channel, HANDLE dump) {
	auto workspace = static_cast<Workspace *>(
			VirtualAlloc(nullptr, sizeof(Workspace), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
	if (!workspace) {
		return false;
	}
	auto &work = *workspace;
	auto snapshot = snapshotFor(channel.fault, channel.version);
	snapshot.threads = {channel.threads, channel.count};
	for (size_t i = 0; i < channel.count; ++i) {
		auto &thread = channel.threads[i];
		thread.nativeContext = nativeContext(channel.contexts[i]);
		thread.stack = stackRange(parent, thread.registers.sp);
		channel.incomplete |= thread.stack.size == 0;
	}
	size_t count = 0;
	auto list = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, channel.parent);
	MODULEENTRY32W entry{};
	entry.dwSize = sizeof(entry);
	if (list != INVALID_HANDLE_VALUE && Module32FirstW(list, &entry)) {
		do {
			if (count == sizeof(work.modules) / sizeof(work.modules[0])) {
				channel.incomplete = true;
				break;
			}
			readModule(parent, entry, work.moduleStorage[count]);
			work.modules[count] = work.moduleStorage[count].module;
			++count;
		} while (Module32NextW(list, &entry));
	}
	if (list != INVALID_HANDLE_VALUE) {
		CloseHandle(list);
	}
	channel.incomplete |= count == 0;
	snapshot.modules = {work.modules, count};
	Output output{dump, channel.maxBytes};
	bool written = channel.full && writeFull(parent, channel, snapshot, work, output);
	if (!written && remaining(channel.deadline) && resetOutput(output)) {
		written = writeMini(parent, channel, snapshot, output);
	}
	VirtualFree(workspace, 0, MEM_RELEASE);
	return written && FlushFileBuffers(dump);
}

uint64_t parseHex(const char *arg) {
	uint64_t result = 0;
	for (size_t i = 0; i < 16; ++i) {
		const char c = arg[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
			return 0;
		}
		result = result * 16 + (c <= '9' ? c - '0' : c - 'a' + 10);
	}
	return arg[16] == 0 ? result : 0;
}

bool isParent(DWORD pid) {
	auto list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (list == INVALID_HANDLE_VALUE) {
		return false;
	}
	PROCESSENTRY32W entry{};
	entry.dwSize = sizeof(entry);
	bool matches = false;
	if (Process32FirstW(list, &entry)) {
		do {
			if (entry.th32ProcessID == GetCurrentProcessId()) {
				matches = entry.th32ParentProcessID == pid;
				break;
			}
		} while (Process32NextW(list, &entry));
	}
	CloseHandle(list);
	return matches;
}

bool sameContainer(const Channel &channel) {
	HANDLE token = nullptr;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		return false;
	}
	LPWSTR sid = nullptr;
	bool ok = containerSid(token, sid);
	CloseHandle(token);
	if (ok) {
		size_t length = 0;
		while (length < 256 && channel.packageSid[length]) { ++length; }
		ok = length < 256
				&& (sid ? StringViewBase<wchar_t>(sid)
										== StringViewBase<wchar_t>(channel.packageSid, length)
						: length == 0);
	}
	if (sid) {
		LocalFree(sid);
	}
	return ok;
}

int service(int argc, const char *const argv[]) {
	if (argc != HandleCount + 3) {
		return 2;
	}
	HANDLE handles[HandleCount];
	for (size_t i = 0; i < HandleCount; ++i) {
		auto value = parseHex(argv[i + 2]);
		DWORD flags = 0;
		handles[i] = reinterpret_cast<HANDLE>(value);
		if (!value || !GetHandleInformation(handles[i], &flags)) {
			return 2;
		}
	}
	auto channel = static_cast<Channel *>(
			MapViewOfFile(handles[Mapping], FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel)));
	if (!channel) {
		return 2;
	}
	int result = 2;
	if (channel->protocol == Protocol && channel->cookie == parseHex(argv[HandleCount + 2])
			&& channel->parent == GetProcessId(handles[Parent]) && isParent(channel->parent)
			&& sameContainer(*channel) && SetEvent(handles[Ready])) {
		HANDLE wait[] = {handles[Parent], handles[Frozen]};
		if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
			channel->written = channel->count && channel->count <= MaxThreads
					&& collect(handles[Parent], *channel, handles[Dump]);
			SetEvent(handles[Done]);
		}
		result = 0;
	}
	UnmapViewOfFile(channel);
	return result;
}

void closeCollector() {
	auto &state = s_collector;
	if (state.quit) {
		SetEvent(state.quit);
	}
	if (state.controller) {
		WaitForSingleObject(state.controller, INFINITE);
		CloseHandle(state.controller);
	}
	if (state.process) {
		TerminateProcess(state.process, 0);
		WaitForSingleObject(state.process, 1'000);
		CloseHandle(state.process);
	}
	if (state.channel) {
		UnmapViewOfFile(state.channel);
	}
	for (auto handle : state.handles) {
		if (handle && handle != INVALID_HANDLE_VALUE) {
			CloseHandle(handle);
		}
	}
	if (state.quit) {
		CloseHandle(state.quit);
	}
	if (state.request) {
		CloseHandle(state.request);
	}
	if (state.released) {
		CloseHandle(state.released);
	}
	if (state.path[0]) {
		DeleteFileW(state.path);
	}
	__builtin_memset(&state, 0, sizeof(state));
}

bool launchCollector() {
	auto &state = s_collector;
	auto &handles = state.handles;
	auto process = GetCurrentProcess();
	SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
	handles[Mapping] = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0,
			sizeof(Channel), nullptr);
	for (auto i : {Frozen, Done, Ready}) {
		handles[i] = CreateEventW(&security, TRUE, FALSE, nullptr);
	}
	state.quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	state.request = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	state.released = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	auto end = state.path;
	append(end, s_state.finalPath);
	append(end, L".part");
	security.lpSecurityDescriptor = s_state.security;
	handles[Dump] = CreateFileW(state.path, GENERIC_WRITE | _DELETE, FILE_SHARE_DELETE, &security,
			CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (handles[Dump] == INVALID_HANDLE_VALUE) {
		state.path[0] = 0;
	}
	if (!DuplicateHandle(process, process, process, &handles[Parent],
				PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, TRUE, 0)) {
		return false;
	}
	for (auto handle : handles) {
		if (!handle || handle == INVALID_HANDLE_VALUE) {
			return false;
		}
	}
	if (!state.quit || !state.request || !state.released) {
		return false;
	}
	state.channel = static_cast<Channel *>(
			MapViewOfFile(handles[Mapping], FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Channel)));
	if (!state.channel) {
		return false;
	}
	LARGE_INTEGER ticks{};
	QueryPerformanceCounter(&ticks);
	state.channel->protocol = Protocol;
	state.channel->parent = GetCurrentProcessId();
	state.channel->cookie = ticks.QuadPart;
	state.channel->full = s_state.mode == CrashDumpMode::Full;
	state.channel->maxBytes = s_state.maxBytes;
	state.channel->version = s_state.version;
	auto sid = state.channel->packageSid;
	append(sid, s_state.packageSid);
	wchar_t command[256] = L"sprt --sprt-internal=crash-collector";
	auto arg = command;
	while (*arg) { ++arg; }
	for (auto handle : handles) {
		append(arg, L" ");
		appendHex(arg, reinterpret_cast<uintptr_t>(handle));
	}
	append(arg, L" ");
	appendHex(arg, state.channel->cookie);
	STARTUPINFOEXW startup{};
	startup.StartupInfo.cb = sizeof(startup);
	SIZE_T size = 0;
	InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
	auto heap = GetProcessHeap();
	startup.lpAttributeList = static_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(heap, 0, size));
	if (!startup.lpAttributeList) {
		return false;
	}
	PROCESS_INFORMATION child{};
	bool started = false;
	if (InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) {
		started = UpdateProcThreadAttribute(startup.lpAttributeList, 0,
						  PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr,
						  nullptr)
				&& platform::spawnSelf(startup, child, command, true);
		DeleteProcThreadAttributeList(startup.lpAttributeList);
	}
	HeapFree(heap, 0, startup.lpAttributeList);
	for (auto handle : handles) { SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0); }
	if (!started) {
		return false;
	}
	state.process = child.hProcess;
	CloseHandle(child.hThread);
	HANDLE ready[] = {handles[Ready], state.process};
	if (WaitForMultipleObjects(2, ready, FALSE, s_state.timeoutMs) != WAIT_OBJECT_0) {
		return false;
	}
	state.controller = CreateThread(nullptr, 0, controller, nullptr, 0, nullptr);
	return state.controller != nullptr;
}

bool requestCapture(const Fault &fault, uint64_t deadline) {
	auto &state = s_collector;
	if (!state.controller) {
		return false;
	}
	state.channel->deadline = deadline;
	state.channel->fault = fault;
	if (!SetEvent(state.request)
			|| WaitForSingleObject(state.released, remaining(deadline) + 10) != WAIT_OBJECT_0
			|| !state.success) {
		TerminateProcess(state.process, 2);
		DeleteFileW(state.path);
		return false;
	}
	if (MoveFileExW(state.path, s_state.finalPath, 0)) {
		return true;
	}
	DeleteFileW(state.path);
	return false;
}
