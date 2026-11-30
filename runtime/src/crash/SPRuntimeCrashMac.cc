// SPDX-License-Identifier: MIT
#include <sprt/runtime/minidump.h>
#include <sprt/runtime/filesystem/lookup.h>
#include <sprt/runtime/log.h>
#include <sprt/runtime/unicode.h>
#include <sprt/cxx/algorithm>
#include <sprt/cxx/atomic>
#include <sprt/cxx/vector>
#include <sprt/runtime/string.h>

#include <stddef.h>
// The SDK string headers expect this Annex K type even with the builtin stddef.h.
typedef __SIZE_TYPE__ rsize_t;
#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFError.h>
#include <CoreFoundation/CFNumber.h>
#include <CoreFoundation/CFString.h>
#if __has_include(<Security/SecTask.h>)
#include <Security/SecTask.h>
#else
#include <dlfcn.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_statistics.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/un.h>
#include <time.h>
#include <sys/ucontext.h>
#include <unistd.h>

namespace sprt::crash::macos {
namespace {

constexpr int Signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
constexpr uint32_t Protocol = 0x5350'0601;
constexpr int ServiceFd = 198, DirectoryFd = 199;
constexpr size_t ThreadLimit = 128, ModuleLimit = 512, StackLimit = 32 * 1'024;
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_AARCH64
constexpr auto Arch = Architecture::Arm64;
using NativeState = arm_thread_state64_t;
constexpr auto StateFlavor = ARM_THREAD_STATE64;
constexpr mach_msg_type_number_t StateCount = ARM_THREAD_STATE64_COUNT;
#else
constexpr auto Arch = Architecture::X86_64;
using NativeState = x86_thread_state64_t;
constexpr auto StateFlavor = x86_THREAD_STATE64;
constexpr mach_msg_type_number_t StateCount = x86_THREAD_STATE64_COUNT;
#endif

// TASK_DYLD_INFO points to the stable prefix of the dyld image table.
struct DyldImages {
	uint32_t version;
	uint32_t count;
	uint64_t array;
};
struct DyldImage {
	uint64_t loadAddress;
	uint64_t filePath;
	uint64_t fileModTime;
};

#if !__has_include(<Security/SecTask.h>)
// The open sysroot ships a reduced set of link stubs for system libraries.
struct SystemApi {
	decltype(&::mach_vm_read_overwrite) readMemory = nullptr;
	int (*renameExclusive)(int, const char *, int, const char *, unsigned) = nullptr;
	decltype(&::getpeereid) peerId = nullptr;
	decltype(&::task_for_pid) taskForPid = nullptr;
	decltype(&::issetugid) isSetUgId = nullptr;
	using SecTask = struct __SecTask *;
	SecTask (*createTask)(CFAllocatorRef) = nullptr;
	CFTypeRef (*copyEntitlement)(SecTask, CFStringRef, CFErrorRef *) = nullptr;

	bool load() {
		auto symbol = [](auto &target, const char *name) {
			target = reinterpret_cast<remove_reference_t<decltype(target)>>(
					::dlsym(RTLD_DEFAULT, name));
		};
		symbol(readMemory, "mach_vm_read_overwrite");
		symbol(renameExclusive, "renameatx_np");
		symbol(peerId, "getpeereid");
		symbol(taskForPid, "task_for_pid");
		symbol(isSetUgId, "issetugid");
		symbol(createTask, "SecTaskCreateFromSelf");
		symbol(copyEntitlement, "SecTaskCopyValueForEntitlement");
		return readMemory && renameExclusive && isSetUgId;
	}
};
SystemApi s_api;
#endif

struct Fault {
	Registers registers;
	uint64_t address = 0;
	uint64_t end = 0;
	uint64_t threadId = 0;
	uint64_t workerId = 0;
	int signal = 0;
	int code = 0;
	uint32_t syndrome = 0;
	bool hardware = false;
	bool incomplete = false;
	uint32_t timestamp = 0;
	mach_port_t port = MACH_PORT_NULL;
};

struct Setup {
	uint32_t version = Protocol;
	pid_t parent = 0;
	uint64_t limit = 0;
	uint32_t timeout = 0;
	char name[48]{};
};

struct State {
	Setup setup;
	bool entry = false;
	bool installed = false;
	bool full = false;
	bool started = false;
	atomic<int> armed{0};
	atomic<uint64_t> deadline{0};
	int dir = -1, emergency = -1, mini = -1, service = -1;
	int channel[2]{-1, -1};
	pid_t child = 0;
	pthread_t worker{};
	char finalName[64]{}, emergencyName[64]{}, miniName[64]{}, fullName[64]{};
	struct sigaction previous[sizeof(Signals) / sizeof(Signals[0])]{};
};
State s_state;

struct Work {
	Thread threads[ThreadLimit]{};
	uint8_t stacks[ThreadLimit][StackLimit]{};
	Module modules[ModuleLimit]{};
	char16_t names[ModuleLimit][512]{};
	uint8_t identifiers[ModuleLimit][64]{};
	size_t count = 0;
	size_t moduleCount = 0;
	bool incomplete = false;
};
Work s_work;

uint64_t now() {
	timespec ts{};
	::clock_gettime(CLOCK_MONOTONIC, &ts);
	return uint64_t(ts.tv_sec) * 1'000 + ts.tv_nsec / 1'000'000;
}

bool waitFor(int fd, short events, uint64_t end) {
	for (;;) {
		auto time = now();
		if (time >= end) {
			return false;
		}
		pollfd item{fd, events, 0};
		auto result = ::poll(&item, 1, int(end - time));
		if (result >= 0 || errno != EINTR) {
			return result > 0 && (item.revents & events);
		}
	}
}

template <class T>
bool packet(int fd, T &data, bool write, uint64_t end) {
	auto bytes = reinterpret_cast<uint8_t *>(&data);
	size_t size = sizeof(T);
	while (size && waitFor(fd, write ? POLLOUT : POLLIN, end)) {
		auto n = write ? ::send(fd, bytes, size, 0) : ::recv(fd, bytes, size, 0);
		if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
			continue;
		}
		if (n <= 0) {
			return false;
		}
		bytes += n;
		size -= n;
	}
	return size == 0;
}

bool socketPair(int (&fds)[2]) {
	if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
		return false;
	}
	for (auto fd : fds) {
		int yes = 1;
		if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 || ::fcntl(fd, F_SETFL, O_NONBLOCK) != 0
				|| ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) != 0) {
			::close(fds[0]);
			::close(fds[1]);
			fds[0] = fds[1] = -1;
			return false;
		}
	}
	return true;
}

Registers decode(const NativeState &state) {
	Registers r;
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_AARCH64
	for (size_t i = 0; i < 29; ++i) { r.integer[i] = state.__x[i]; }
	r.integer[29] = __darwin_arm_thread_state64_get_fp(state);
	r.integer[30] = __darwin_arm_thread_state64_get_lr(state);
	r.pc = __darwin_arm_thread_state64_get_pc(state);
	r.sp = __darwin_arm_thread_state64_get_sp(state);
	r.flags = state.__cpsr;
#else
	uint64_t values[] = {state.__rax, state.__rcx, state.__rdx, state.__rbx, state.__rsp,
		state.__rbp, state.__rsi, state.__rdi, state.__r8, state.__r9, state.__r10, state.__r11,
		state.__r12, state.__r13, state.__r14, state.__r15};
	__builtin_memcpy(r.integer, values, sizeof(values));
	r.pc = state.__rip;
	r.sp = state.__rsp;
	r.flags = uint32_t(state.__rflags);
	r.codeSegment = uint16_t(state.__cs);
#endif
	return r;
}

uint64_t threadId(thread_t thread) {
	thread_identifier_info_data_t info{};
	mach_msg_type_number_t count = THREAD_IDENTIFIER_INFO_COUNT;
	return ::thread_info(thread, THREAD_IDENTIFIER_INFO, reinterpret_cast<thread_info_t>(&info),
				   &count)
					== KERN_SUCCESS
			? info.thread_id
			: 0;
}

bool memory(task_t task, uint64_t addr, void *out, size_t size) {
	mach_vm_size_t read = 0;
#if __has_include(<Security/SecTask.h>)
	auto reader = ::mach_vm_read_overwrite;
#else
	auto reader = s_api.readMemory;
#endif
	return reader(task, addr, size, reinterpret_cast<mach_vm_address_t>(out), &read) == KERN_SUCCESS
			&& read == size;
}

struct Output {
	int fd;
	uint64_t limit;
};
bool writeFile(void *data, uint64_t offset, const uint8_t *bytes, size_t size) {
	auto &out = *static_cast<Output *>(data);
	if (offset > out.limit || size > out.limit - offset) {
		return false;
	}
	while (size) {
		auto n = ::pwrite(out.fd, bytes, size, off_t(offset));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n <= 0) {
			return false;
		}
		size -= n;
		offset += n;
		bytes += n;
	}
	return true;
}

bool publish(int dir, const char *temp, const char *final) {
#if __has_include(<Security/SecTask.h>)
	return ::renameatx_np(dir, temp, dir, final, RENAME_EXCL) == 0;
#else
	constexpr unsigned RenameExclusive = 4; // RENAME_EXCL
	return s_api.renameExclusive(dir, temp, dir, final, RenameExclusive) == 0;
#endif
}

bool synchronous(int signal, const siginfo_t &info, uint32_t syndrome) {
	if (signal == SIGABRT || info.si_code >= SI_USER) {
		return false;
	}
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_AARCH64
	// The kernel can report SEGV_ACCERR for both a fault and pthread_kill.
	auto kind = syndrome >> 26;
	if (signal == SIGSEGV || signal == SIGBUS) {
		return kind >= 0x20 && kind <= 0x26; // instruction, data and alignment faults
	}
	return kind != 0x15 && info.si_code > 0; // SVC at the end of a syscall
#else
	if (signal == SIGSEGV || signal == SIGBUS) {
		return syndrome == 13 || syndrome == 14 || syndrome == 17;
	}
	return info.si_code > 0;
#endif
}

Exception exception(const Fault &fault, uint32_t tid, uint64_t (&parameters)[4]) {
	parameters[0] = uint32_t(fault.signal);
	parameters[1] = uint64_t(int64_t(fault.code));
	parameters[2] = fault.address;
	parameters[3] = fault.syndrome;
	Exception result{tid, EXC_SOFTWARE, uint32_t(fault.signal), {parameters, 4}, EXC_SOFT_SIGNAL};
	if (!fault.hardware) {
		return result;
	}
	switch (fault.signal) {
	case SIGSEGV:
	case SIGBUS:
		result.code = EXC_BAD_ACCESS;
		result.flags = fault.signal == SIGSEGV && fault.code == SEGV_ACCERR
				? KERN_PROTECTION_FAILURE
				: KERN_INVALID_ADDRESS;
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_AARCH64
		if (auto status = fault.syndrome & 0x3f; status >= 4 && status <= 7) {
			result.flags = KERN_INVALID_ADDRESS; // ARM translation fault.
		}
#endif
		result.instruction = fault.address;
		break;
	case SIGILL:
		result.code = EXC_BAD_INSTRUCTION;
		result.flags = 0;
		result.instruction = fault.registers.pc;
		break;
	case SIGFPE:
		result.code = EXC_ARITHMETIC;
		result.flags = 0;
		result.instruction = fault.registers.pc;
		break;
	default: break;
	}
	return result;
}

Snapshot initSnapshot(Work &work, const Fault &fault, uint64_t (&parameters)[4]) {
	work.count = 1;
	work.threads[0] = {};
	work.threads[0].registers = fault.registers;
	work.threads[0].id =
			fault.threadId && fault.threadId <= UINT32_MAX ? uint32_t(fault.threadId) : 1;
	Snapshot snapshot;
	snapshot.architecture = Arch;
	snapshot.platform = Platform::MacOS;
	snapshot.timestamp = fault.timestamp;
	snapshot.exception = exception(fault, work.threads[0].id, parameters);
	snapshot.threads = {work.threads, 1};
	return snapshot;
}

void addThread(task_t task, thread_t thread, Work &work, const Fault &fault) {
	auto id = threadId(thread);
	if ((task == mach_task_self() && thread == fault.port)
			|| (id && (id == fault.threadId || id == fault.workerId))) {
		return;
	}
	NativeState state{};
	auto count = StateCount;
	if (work.count >= ThreadLimit
			|| ::thread_get_state(thread, StateFlavor, reinterpret_cast<thread_state_t>(&state),
					   &count)
					!= KERN_SUCCESS) {
		work.incomplete = true;
		return;
	}
	auto &entry = work.threads[work.count];
	entry = {};
	auto available = [&](uint32_t candidate) {
		for (size_t i = 0; i < work.count; ++i) {
			if (work.threads[i].id == candidate) {
				return false;
			}
		}
		return true;
	};
	uint32_t number = id <= UINT32_MAX ? uint32_t(id) : 0;
	if (!number || !available(number)) {
		number = 1;
		while (!available(number)) { ++number; }
	}
	entry.id = number;
	entry.registers = decode(state);
	++work.count;
}

struct Threads {
	thread_act_array_t list = nullptr;
	mach_msg_type_number_t count = 0;
	bool stopped[ThreadLimit]{};

	bool open(task_t task) { return ::task_threads(task, &list, &count) == KERN_SUCCESS; }
	void suspend(thread_t worker, thread_t fault, uint64_t until) {
		for (size_t i = 0; i < count && i < ThreadLimit && now() < until; ++i) {
			if (list[i] != worker && list[i] != fault) {
				stopped[i] = ::thread_suspend(list[i]) == KERN_SUCCESS;
			}
		}
	}
	~Threads() {
		for (size_t i = 0; i < count; ++i) {
			if (i < ThreadLimit && stopped[i]) {
				::thread_resume(list[i]);
			}
			::mach_port_deallocate(mach_task_self(), list[i]);
		}
		if (list) {
			::mach_vm_deallocate(mach_task_self(), reinterpret_cast<mach_vm_address_t>(list),
					count * sizeof(thread_t));
		}
	}
};

bool addModule(task_t task, Work &work, uint64_t base, StringView path) {
	mach_header_64 mh{};
	if (work.moduleCount == ModuleLimit || !memory(task, base, &mh, sizeof(mh))
			|| mh.magic != MH_MAGIC_64 || mh.ncmds > 1'024 || mh.sizeofcmds > 1'048'576) {
		return false;
	}
	uint64_t textSize = 0, offset = sizeof(mh);
	bool hasUuid = false;
	uint8_t uuid[16]{};
	for (uint32_t i = 0; i < mh.ncmds; ++i) {
		load_command lc{};
		if (offset > sizeof(mh) + mh.sizeofcmds || sizeof(lc) > sizeof(mh) + mh.sizeofcmds - offset
				|| !memory(task, base + offset, &lc, sizeof(lc)) || lc.cmdsize < sizeof(lc)
				|| lc.cmdsize > sizeof(mh) + mh.sizeofcmds - offset) {
			return false;
		}
		if (lc.cmd == LC_SEGMENT_64 && lc.cmdsize >= sizeof(segment_command_64)) {
			segment_command_64 segment{};
			if (memory(task, base + offset, &segment, sizeof(segment))
					&& segment.vmsize <= UINT64_MAX - segment.vmaddr) {
				if (__builtin_memcmp(segment.segname, "__TEXT", 7) == 0) {
					textSize = segment.vmsize;
				}
			}
		} else if (lc.cmd == LC_UUID && lc.cmdsize >= sizeof(uuid_command)) {
			uuid_command command{};
			if (memory(task, base + offset, &command, sizeof(command))) {
				__builtin_memcpy(uuid, command.uuid, sizeof(uuid));
				hasUuid = true;
			}
		}
		offset += lc.cmdsize;
	}
	if (!textSize || textSize > UINT32_MAX) {
		return false;
	}
	auto index = work.moduleCount++;
	auto &module = work.modules[index];
	module = {};
	module.base = base;
	module.size = uint32_t(textSize);
	size_t length = 0;
	while (!path.empty() && length < 510) {
		uint8_t consumed = 0;
		auto code = unicode::utf8Decode32(path.data(), path.size(), consumed);
		unicode::utf16EncodeCb([&](char16_t ch) { work.names[index][length++] = ch; }, code);
		path += consumed ? consumed : 1;
	}
	module.name = {work.names[index], length};
	if (hasUuid) {
		auto out = work.identifiers[index];
		__builtin_memset(out, 0, 25);
		__builtin_memcpy(out, "RSDS", 4);
		const unsigned order[] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
		for (size_t i = 0; i < 16; ++i) { out[4 + i] = uuid[order[i]]; }
		module.codeView = {out, 25};
	}
	return true;
}

void modules(task_t task, Work &work, uint64_t end) {
	task_dyld_info_data_t info{};
	mach_msg_type_number_t count = TASK_DYLD_INFO_COUNT;
	DyldImages dyld{};
	if (::task_info(task, TASK_DYLD_INFO, reinterpret_cast<task_info_t>(&info), &count)
					!= KERN_SUCCESS
			|| info.all_image_info_size < sizeof(dyld)
			|| !memory(task, info.all_image_info_addr, &dyld, sizeof(dyld)) || !dyld.array) {
		work.incomplete = true;
		return;
	}
	work.moduleCount = 0;
	size_t i = 0;
	for (; i < dyld.count && now() < end && work.moduleCount < ModuleLimit; ++i) {
		DyldImage image{};
		if (!memory(task, dyld.array + i * sizeof(image), &image, sizeof(image))) {
			work.incomplete = true;
			break;
		}
		char path[1'024]{};
		size_t length = 0;
		while (length + 1 < sizeof(path)) {
			char bytes[32];
			const auto address = image.filePath + length;
			if (!memory(task, address, bytes, sizeof(bytes))) {
				break;
			}
			size_t j = 0;
			while (j < sizeof(bytes) && bytes[j] && length + 1 < sizeof(path)) {
				path[length++] = bytes[j++];
			}
			if (j < sizeof(bytes)) {
				break;
			}
		}
		if (!addModule(task, work, image.loadAddress, {path, length})) {
			work.incomplete = true;
		}
	}
	work.incomplete |= i < dyld.count;
}

kern_return_t region(task_t task, mach_vm_address_t &address, mach_vm_size_t &size,
		vm_region_submap_info_data_64_t &info) {
	natural_t depth = 32;
	mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
	auto result = ::mach_vm_region_recurse(task, &address, &size, &depth,
			reinterpret_cast<vm_region_recurse_info_t>(&info), &count);
	if (result == KERN_SUCCESS && (info.is_submap || !size)) {
		return KERN_FAILURE;
	}
	return result;
}

void stacks(task_t task, Work &work, uint64_t limit, uint64_t end) {
	auto metadata = (work.count * 1'440 + work.moduleCount * 1'240 + 4'096);
	auto left = limit > metadata ? limit - metadata : 0;
	for (size_t i = 0; i < work.count; ++i) {
		auto &thread = work.threads[i];
		auto sp = thread.registers.sp;
		mach_vm_address_t base = sp;
		mach_vm_size_t size = 0;
		vm_region_submap_info_data_64_t info{};
		if (!left || now() >= end || region(task, base, size, info) != KERN_SUCCESS
				|| !(info.protection & VM_PROT_READ) || sp < base || sp - base >= size) {
			work.incomplete = true;
			continue;
		}
		auto length = min<uint64_t>(min<uint64_t>(size - (sp - base), StackLimit), left);
		if (memory(task, sp, work.stacks[i], length)) {
			thread.stack = {sp, length};
			left -= length;
		} else {
			work.incomplete = true;
		}
	}
}

bool readStack(void *data, uint64_t addr, uint8_t *out, size_t size) {
	auto &work = *static_cast<Work *>(data);
	for (size_t i = 0; i < work.count; ++i) {
		auto range = work.threads[i].stack;
		if (addr >= range.address && addr - range.address <= range.size
				&& size <= range.size - (addr - range.address)) {
			__builtin_memcpy(out, work.stacks[i] + addr - range.address, size);
			return true;
		}
	}
	return false;
}

void closeFd(int &fd) {
	if (fd >= 0) {
		::close(fd);
		fd = -1;
	}
}

bool fullDump(task_t task, int dir, const Setup &setup, Fault &fault) {
	auto &work = s_work;
	uint64_t parameters[4];
	auto snapshot = initSnapshot(work, fault, parameters);
	work.incomplete = fault.incomplete;
	{
		Threads threads;
		if (!threads.open(task)) {
			return false;
		}
		for (size_t i = 0; i < threads.count && i < ThreadLimit && now() < fault.end; ++i) {
			addThread(task, threads.list[i], work, fault);
		}
		work.incomplete |= threads.count > ThreadLimit;
	}
	modules(task, work, fault.end);
	stacks(task, work, setup.limit, fault.end);
	snapshot.threads = {work.threads, work.count};
	snapshot.modules = {work.modules, work.moduleCount};

	using Ranges = __malloc_vector<MemoryRange>;
	using Regions = __malloc_vector<MemoryRegion>;
	Regions regions;
	Ranges ranges;
	__malloc_vector<bool> readable;
	const char *reason =
			work.incomplete ? "full: incomplete Mach thread, stack or module coverage" : nullptr;
	auto captureEnd = fault.end - min(uint32_t(150), setup.timeout / 10);
	uint64_t cursor = 0;
	while (regions.size() < 16'384 && now() < captureEnd) {
		mach_vm_address_t address = cursor;
		mach_vm_size_t size = 0;
		vm_region_submap_info_data_64_t info{};
		auto result = region(task, address, size, info);
		if (result == KERN_INVALID_ADDRESS) {
			break;
		}
		if (result != KERN_SUCCESS || address < cursor || size > UINT64_MAX - address) {
			reason = "full: incomplete Mach VM map";
			break;
		}
		auto readableRegion = (info.protection & VM_PROT_READ) != 0;
		auto protect = (info.protection & VM_PROT_EXECUTE)
				? ((info.protection & VM_PROT_WRITE) ? 0x40u
								  : readableRegion	 ? 0x20u
													 : 0x10u)
				: ((info.protection & VM_PROT_WRITE) ? 4u
								  : readableRegion	 ? 2u
													 : 1u);
		regions.emplace_back(MemoryRegion{{address, size}, protect, 0x1000, 0x2'0000});
		readable.emplace_back(readableRegion && info.user_tag != VM_MEMORY_IOKIT);
		cursor = address + size;
	}
	if (regions.size() == 16'384 || now() >= captureEnd) {
		reason = "full: Mach VM map budget exhausted";
	}
	snapshot.regions = regions;
	snapshot.coverage = Coverage::Partial;
	snapshot.coverageReason = "full: incomplete Mach snapshot";
	constexpr uint32_t RangeLimit = 4'096;
	auto payload = measureMinidumpPrefix(snapshot, RangeLimit);
	if (!payload || payload >= setup.limit || regions.empty()) {
		return false;
	}
	char temporary[64]{}, final[64]{};
	::snprintf(temporary, sizeof(temporary), "%s.full.part", setup.name);
	::snprintf(final, sizeof(final), "%s.dmp", setup.name);
	auto fd = ::openat(dir, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0) {
		return false;
	}
	auto offset = payload;
	Output output{fd, setup.limit};
	uint8_t buffer[64 * 1'024];
	bool ok = true, exhausted = false;
	const auto page = uint64_t(::getpagesize());
	for (size_t i = 0; i < regions.size() && !exhausted && ok; ++i) {
		if (!readable[i]) {
			continue;
		}
		auto address = regions[i].range.address, left = regions[i].range.size;
		while (left) {
			auto size = min<uint64_t>(sizeof(buffer), min<uint64_t>(left, setup.limit - offset));
			if (!size || now() >= captureEnd || ranges.size() == RangeLimit) {
				reason = !size						  ? "full: Mach byte limit reached"
						: ranges.size() == RangeLimit ? "full: Mach range limit reached"
													  : "full: Mach capture timed out";
				exhausted = true;
				break;
			}
			if (!memory(task, address, buffer, size)) {
				size = min(size, page);
				if (!memory(task, address, buffer, size)) {
					if (!reason) {
						reason = "full: unreadable Mach pages";
					}
					address += size;
					left -= size;
					continue;
				}
			}
			if (!writeFile(&output, offset, buffer, size)) {
				ok = false;
				break;
			}
			if (!ranges.empty() && ranges.back().address + ranges.back().size == address) {
				ranges.back().size += size;
			} else {
				ranges.emplace_back(MemoryRange{address, size});
			}
			address += size;
			left -= size;
			offset += size;
		}
	}
	snapshot.memory = ranges;
	snapshot.coverage = reason ? Coverage::Partial : Coverage::Full;
	snapshot.coverageReason = reason ? StringView(reason) : StringView();
	ok = ok && !ranges.empty()
			&& finishMinidump(snapshot, {&work, readStack}, {&output, writeFile}, payload)
			&& now() < fault.end;
	closeFd(fd);
	ok = ok && publish(dir, temporary, final);
	::unlinkat(dir, temporary, 0);
	return ok;
}

bool entitled(CFStringRef key) {
#if __has_include(<Security/SecTask.h>)
	auto create = ::SecTaskCreateFromSelf;
	auto copy = ::SecTaskCopyValueForEntitlement;
#else
	auto create = s_api.createTask;
	auto copy = s_api.copyEntitlement;
	if (!create || !copy) {
		return false;
	}
#endif
	auto task = create(kCFAllocatorDefault);
	if (!task) {
		return false;
	}
	auto value = copy(task, key, nullptr);
	auto yes = value && CFEqual(value, kCFBooleanTrue);
	if (value) {
		CFRelease(value);
	}
	CFRelease(task);
	return yes;
}

void stopService() {
	closeFd(s_state.service);
	if (s_state.child > 0) {
		int status = 0;
		auto deadline = now() + 50;
		pid_t result;
		do {
			result = ::waitpid(s_state.child, &status, WNOHANG);
			if (result != 0) {
				break;
			}
			timespec wait{0, 1'000'000};
			::nanosleep(&wait, nullptr);
		} while (now() < deadline);
		if (result == 0) {
			::kill(s_state.child, SIGKILL);
			deadline = now() + 50;
			do {
				result = ::waitpid(s_state.child, &status, WNOHANG);
				if (result != 0) {
					break;
				}
				timespec wait{0, 1'000'000};
				::nanosleep(&wait, nullptr);
			} while (now() < deadline);
		}
		s_state.child = 0;
		::unlinkat(s_state.dir, s_state.fullName, 0);
	}
}

bool spawn() {
	if (!s_state.entry || entitled(CFSTR("com.apple.security.app-sandbox"))
			|| !entitled(CFSTR("com.apple.security.get-task-allow"))) {
		return false;
	}
	char program[4'096];
	uint32_t pathSize = sizeof(program);
	int fds[2];
	if (_NSGetExecutablePath(program, &pathSize) != 0 || !socketPair(fds)) {
		return false;
	}
	auto channel = ::fcntl(fds[1], F_DUPFD_CLOEXEC, DirectoryFd + 1);
	auto dir = ::fcntl(s_state.dir, F_DUPFD_CLOEXEC, DirectoryFd + 1);
	closeFd(fds[1]);
	posix_spawn_file_actions_t actions;
	auto error = ::posix_spawn_file_actions_init(&actions);
	if (!error) {
		if (channel >= 0 && dir >= 0
				&& ::posix_spawn_file_actions_adddup2(&actions, channel, ServiceFd) == 0
				&& ::posix_spawn_file_actions_adddup2(&actions, dir, DirectoryFd) == 0) {
			char role[] = "--sprt-internal=crash-collector";
			char *args[] = {program, role, nullptr};
			char *env[] = {nullptr};
			error = ::posix_spawn(&s_state.child, program, &actions, nullptr, args, env);
		} else {
			error = EINVAL;
		}
		::posix_spawn_file_actions_destroy(&actions);
	}
	closeFd(channel);
	closeFd(dir);
	s_state.service = fds[0];
	uint32_t reply = 0;
	auto end = now() + min(uint32_t(500), s_state.setup.timeout);
	if (error || !packet(s_state.service, s_state.setup, true, end)
			|| !packet(s_state.service, reply, false, end) || reply != Protocol) {
		stopService();
		return false;
	}
	return true;
}

bool localDump(Fault &fault, thread_t worker, const char *reason) {
	auto &state = s_state;
	auto &work = s_work;
	uint64_t parameters[4];
	work.incomplete = false;
	auto snapshot = initSnapshot(work, fault, parameters);
	{
		const auto end = min(fault.end, now() + 200);
		Threads threads;
		if (!threads.open(mach_task_self())) {
			work.incomplete = true;
		} else {
			threads.suspend(worker, fault.port, end);
			for (size_t i = 0; i < threads.count && i < ThreadLimit && now() < end; ++i) {
				if (threads.stopped[i]) {
					addThread(mach_task_self(), threads.list[i], work, fault);
				} else if (threads.list[i] != worker && threads.list[i] != fault.port) {
					work.incomplete = true;
				}
			}
			work.incomplete |= threads.count > ThreadLimit;
		}
		stacks(mach_task_self(), work, min(state.setup.limit, uint64_t(8 * 1'024 * 1'024)), end);
	}
	modules(mach_task_self(), work, min(fault.end, now() + 250));
	if (reason || work.incomplete || !work.moduleCount) {
		snapshot.coverage = Coverage::Partial;
		snapshot.coverageReason =
				reason ? reason : "incomplete Mach thread, stack or module coverage";
	}
	snapshot.threads = {work.threads, work.count};
	snapshot.modules = {work.modules, work.moduleCount};
	Output output{state.mini, state.setup.limit};
	return writeMinidump(snapshot, {&work, readStack}, {&output, writeFile})
			&& publish(state.dir, state.miniName, state.finalName);
}

void *workerMain(void *) {
	auto &state = s_state;
	pollfd item{state.channel[1], POLLIN, 0};
	int result;
	do { result = ::poll(&item, 1, -1); } while (result < 0 && errno == EINTR);
	Fault fault{};
	if (result <= 0 || !(item.revents & POLLIN)
			|| !packet(state.channel[1], fault, false, now() + state.setup.timeout)) {
		return nullptr;
	}
	auto worker = mach_thread_self();
	auto ownsPort = ::mach_port_mod_refs(mach_task_self(), fault.port, MACH_PORT_RIGHT_SEND, 1)
			== KERN_SUCCESS;
	fault.threadId = ownsPort ? threadId(fault.port) : 0;
	fault.workerId = threadId(worker);
	uint32_t finished = 0;
	const char *reason = state.full ? "full: Mach task access unavailable" : nullptr;
	if (state.service >= 0 && fault.threadId) {
		Threads threads;
		const auto end = fault.end - min(uint32_t(500), state.setup.timeout / 3);
		if (threads.open(mach_task_self())) {
			threads.suspend(worker, fault.port, end);
			bool frozen = threads.count <= ThreadLimit;
			for (size_t i = 0; i < threads.count && i < ThreadLimit; ++i) {
				frozen &= threads.stopped[i] || threads.list[i] == worker
						|| threads.list[i] == fault.port;
			}
			auto remote = fault;
			remote.end = end;
			remote.incomplete = !frozen;
			if (packet(state.service, remote, true, end)) {
				packet(state.service, finished, false, end);
			}
		}
		reason = "full: Mach collector failed or timed out";
	}
	if (state.service >= 0) {
		stopService();
	}
	if (!finished) {
		finished = localDump(fault, worker, reason) ? 1 : 0;
	}
	if (ownsPort) {
		::mach_port_deallocate(mach_task_self(), fault.port);
	}
	::mach_port_deallocate(mach_task_self(), worker);
	packet(state.channel[1], finished, true, fault.end);
	return nullptr;
}

void fatal(int signal, siginfo_t *info, void *context) {
	auto &state = s_state;
	const auto savedErrno = errno;
	const auto *machine = static_cast<ucontext_t *>(context)->uc_mcontext;
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_AARCH64
	const auto syndrome = machine->__es.__esr;
#else
	const auto syndrome = uint32_t(machine->__es.__trapno);
#endif
	const auto hardware = synchronous(signal, *info, syndrome);
	int expected = 1;
	if (state.armed.compare_exchange_strong(expected, 2, memory_order_acq_rel)) {
		Fault fault{};
		fault.port = mach_thread_self();
		fault.registers = decode(machine->__ss);
		fault.signal = signal;
		fault.code = info->si_code;
		fault.syndrome = syndrome;
		fault.hardware = hardware;
		if (hardware) {
			fault.address = reinterpret_cast<uintptr_t>(info->si_addr);
		}
		fault.timestamp = uint32_t(::time(nullptr));
		fault.end = now() + state.setup.timeout;
		state.deadline.store(fault.end, memory_order_release);
		uint32_t result = 0;
		if (!state.started || !packet(state.channel[0], fault, true, fault.end)
				|| !packet(state.channel[0], result, false, fault.end) || !result) {
			Thread thread{};
			thread.id = 1;
			thread.registers = fault.registers;
			uint64_t parameters[4];
			Snapshot snapshot;
			snapshot.architecture = Arch;
			snapshot.platform = Platform::MacOS;
			snapshot.timestamp = fault.timestamp;
			snapshot.coverage = Coverage::Emergency;
			snapshot.coverageReason = "Mach worker unavailable";
			snapshot.exception = exception(fault, thread.id, parameters);
			snapshot.threads = {&thread, 1};
			Output output{state.emergency, state.setup.limit};
			if (writeMinidump(snapshot, {}, {&output, writeFile})) {
				publish(state.dir, state.emergencyName, state.finalName);
			}
		}
		::mach_port_deallocate(mach_task_self(), fault.port);
		::unlinkat(state.dir, state.emergencyName, 0);
		::unlinkat(state.dir, state.miniName, 0);
		state.armed.store(3, memory_order_release);
	} else if (expected == 2) {
		auto fallback = now() + state.setup.timeout;
		while (state.armed.load(memory_order_acquire) == 2) {
			auto deadline = state.deadline.load(memory_order_acquire);
			if (now() >= (deadline ? deadline : fallback)) {
				break;
			}
			timespec ts{0, 1'000'000};
			::nanosleep(&ts, nullptr);
		}
	}
	for (size_t i = 0; i < sizeof(Signals) / sizeof(Signals[0]); ++i) {
		if (Signals[i] == signal) {
			::sigaction(signal, &state.previous[i], nullptr);
			break;
		}
	}
	if (!hardware) {
		::raise(signal);
	}
	errno = savedErrno;
}

uint64_t numeric(const char *key, uint64_t fallback, uint64_t low, uint64_t high) {
	if (auto value = ::getenv(key)) {
		char *end = nullptr;
		errno = 0;
		auto n = ::strtoull(value, &end, 10);
		if (value[0] >= '0' && value[0] <= '9' && !*end && !errno && n >= low && n <= high) {
			return n;
		}
		oslog::vpwarn(__SPRT_LOCATION, "crash-dump", "Invalid crash budget", key);
	}
	return fallback;
}

bool openDirectory(StringView view, bool make) {
	if (view.empty() || view.front() != '/') {
		return false;
	}
	auto path = view.str<__malloc_string>();
	if (make) {
		for (size_t i = 1; i < path.size(); ++i) {
			if (path[i] == '/') {
				path[i] = 0;
				::mkdir(path.c_str(), 0700);
				path[i] = '/';
			}
		}
		::mkdir(path.c_str(), 0700);
		path.append("/crash-dumps");
		::mkdir(path.c_str(), 0700);
	}
	auto dir = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct stat info{};
	if (dir < 0 || ::fstat(dir, &info) != 0 || info.st_uid != ::geteuid()
			|| (info.st_mode & 0077)) {
		closeFd(dir);
		return false;
	}
	s_state.dir = dir;
	return true;
}

void release() {
	auto &state = s_state;
	closeFd(state.channel[0]);
	if (state.started) {
		::pthread_join(state.worker, nullptr);
		state.started = false;
	}
	closeFd(state.channel[1]);
	stopService();
	if (state.dir >= 0) {
		if (state.emergency >= 0) {
			::unlinkat(state.dir, state.emergencyName, 0);
		}
		if (state.mini >= 0) {
			::unlinkat(state.dir, state.miniName, 0);
		}
	}
	closeFd(state.emergency);
	closeFd(state.mini);
	closeFd(state.dir);
	setThreadStacksEnabled(false);
	unregisterCrashThread();
}

} // namespace

void setEntry(bool valid) { s_state.entry = valid; }

int runCollector(int argc) {
#if __has_include(<Security/SecTask.h>)
	auto peerId = ::getpeereid;
	auto taskForPid = ::task_for_pid;
#else
	if (!s_api.load() || !s_api.peerId || !s_api.taskForPid) {
		return 2;
	}
	auto peerId = s_api.peerId;
	auto taskForPid = s_api.taskForPid;
#endif
	uid_t uid = 0;
	gid_t gid = 0;
	struct stat info{};
	pid_t parent = 0;
	socklen_t size = sizeof(parent);
	if (argc != 2 || peerId(ServiceFd, &uid, &gid) != 0 || uid != ::getuid()
			|| ::getsockopt(ServiceFd, SOL_LOCAL, LOCAL_PEERPID, &parent, &size) != 0
			|| parent != ::getppid() || ::fstat(DirectoryFd, &info) != 0 || info.st_uid != uid
			|| !S_ISDIR(info.st_mode) || (info.st_mode & 0077)) {
		return 2;
	}
	Setup setup{};
	if (!packet(ServiceFd, setup, false, now() + 750) || setup.version != Protocol
			|| setup.parent != parent || setup.limit < 4'096 || setup.limit > INT64_MAX
			|| setup.timeout < 50 || setup.timeout > 60'000 || !setup.name[0]
			|| setup.name[sizeof(setup.name) - 1]) {
		return 2;
	}
	for (auto c : StringView(setup.name)) {
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '-')) {
			return 2;
		}
	}
	task_t task = MACH_PORT_NULL;
	if (taskForPid(mach_task_self(), setup.parent, &task) != KERN_SUCCESS || !task) {
		return 2;
	}
	uint32_t ready = Protocol;
	if (!packet(ServiceFd, ready, true, now() + 750)) {
		return 2;
	}
	pollfd item{ServiceFd, POLLIN, 0};
	int result;
	do { result = ::poll(&item, 1, -1); } while (result < 0 && errno == EINTR);
	Fault fault{};
	if (result <= 0 || !(item.revents & POLLIN)
			|| !packet(ServiceFd, fault, false, now() + setup.timeout)
			|| fault.end > now() + setup.timeout || ::getppid() != parent) {
		return 2;
	}
	uint32_t written = fullDump(task, DirectoryFd, setup, fault) ? 1 : 0;
	::mach_port_deallocate(mach_task_self(), task);
	packet(ServiceFd, written, true, fault.end);
	return written ? 0 : 1;
}

void initialize(const CrashConfig &config) {
	auto &state = s_state;
	if (state.installed) {
		return;
	}
#if __has_include(<Security/SecTask.h>)
	if (::issetugid()) {
#else
	if (!s_api.load() || s_api.isSetUgId()) {
#endif
		return;
	}
	auto mode = config.mode;
	if (auto value = ::getenv("SPRT_CRASH_DUMP_MODE")) {
		StringView str(value);
		if (str == "off" || str == "mini" || str == "full") {
			mode = str == "off"		? CrashDumpMode::Off
					: str == "mini" ? CrashDumpMode::Mini
									: CrashDumpMode::Full;
		} else {
			oslog::vpwarn(__SPRT_LOCATION, "crash-dump", "Invalid SPRT_CRASH_DUMP_MODE");
		}
	}
	if (mode == CrashDumpMode::Off) {
		return;
	}
	auto path = config.directory;
	if (auto value = ::getenv("SPRT_CRASH_DUMP_DIR")) {
		if (value[0] == '/') {
			path = value;
		} else {
			oslog::vpwarn(__SPRT_LOCATION, "crash-dump", "Invalid SPRT_CRASH_DUMP_DIR");
		}
	}
	if (path.empty()) {
		using namespace filesystem;
		enumeratePaths(LocationCategory::AppData, LookupFlags::Private | LookupFlags::Writable,
				[&](const LocationInfo &location, StringView) {
			return location.interface != getDefaultInterface()
					|| !openDirectory(location.path, true);
		});
	} else {
		openDirectory(path, false);
	}
	if (state.dir < 0) {
		oslog::vpwarn(__SPRT_LOCATION, "crash-dump", "Cannot open private dump directory");
		return;
	}
	state.full = mode == CrashDumpMode::Full;
	const auto defaultSize = uint64_t(state.full ? 512 : 8) * 1'024 * 1'024;
	state.setup.limit = numeric("SPRT_CRASH_DUMP_MAX_BYTES",
			config.maxBytes >= 4'096 && config.maxBytes <= INT64_MAX ? config.maxBytes
																	 : defaultSize,
			4'096, INT64_MAX);
	state.setup.timeout = uint32_t(numeric("SPRT_CRASH_DUMP_TIMEOUT_MS",
			config.timeoutMs >= 50 && config.timeoutMs <= 60'000 ? config.timeoutMs
					: state.full								 ? 10'000
																 : 2'000,
			50, 60'000));
	state.setup.parent = ::getpid();
	uint64_t nonce;
	::arc4random_buf(&nonce, sizeof(nonce));
	::snprintf(state.setup.name, sizeof(state.setup.name), "%x-%llx", unsigned(state.setup.parent),
			static_cast<unsigned long long>(nonce));
	::snprintf(state.finalName, sizeof(state.finalName), "%s.dmp", state.setup.name);
	::snprintf(state.emergencyName, sizeof(state.emergencyName), "%s.emergency.part",
			state.setup.name);
	::snprintf(state.miniName, sizeof(state.miniName), "%s.mini.part", state.setup.name);
	::snprintf(state.fullName, sizeof(state.fullName), "%s.full.part", state.setup.name);
	state.emergency =
			::openat(state.dir, state.emergencyName, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (state.emergency < 0) {
		release();
		return;
	}
	state.mini = ::openat(state.dir, state.miniName, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	s_work.moduleCount = 0;
	s_work.incomplete = false;
	modules(mach_task_self(), s_work, now() + 500);
	if (state.full) {
		spawn();
	}
	if (state.mini >= 0 && socketPair(state.channel)) {
		state.started = ::pthread_create(&state.worker, nullptr, workerMain, nullptr) == 0;
	}
	setThreadStacksEnabled(true);
	if (!registerCrashThread()) {
		release();
		return;
	}
	struct sigaction action{};
	action.sa_sigaction = fatal;
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&action.sa_mask);
	for (auto signal : Signals) { sigaddset(&action.sa_mask, signal); }
	size_t installed = 0;
	for (auto signal : Signals) {
		if (::sigaction(signal, &action, &state.previous[installed]) != 0) {
			while (installed) {
				--installed;
				::sigaction(Signals[installed], &state.previous[installed], nullptr);
			}
			release();
			return;
		}
		++installed;
	}
	state.deadline.store(0, memory_order_relaxed);
	state.armed.store(1, memory_order_release);
	state.installed = true;
}

void terminate() {
	auto &state = s_state;
	if (!state.installed) {
		return;
	}
	auto armed = state.armed.load(memory_order_acquire);
	for (;;) {
		if (armed == 2) {
			timespec wait{0, 1'000'000};
			::nanosleep(&wait, nullptr);
			armed = state.armed.load(memory_order_acquire);
		} else if (state.armed.compare_exchange_weak(armed, 0, memory_order_acq_rel)) {
			break;
		}
	}
	for (size_t i = 0; i < sizeof(Signals) / sizeof(Signals[0]); ++i) {
		struct sigaction active{};
		if (::sigaction(Signals[i], nullptr, &active) == 0 && (active.sa_flags & SA_SIGINFO)
				&& active.sa_sigaction == fatal) {
			::sigaction(Signals[i], &state.previous[i], nullptr);
		}
	}
	state.installed = false;
	release();
}

} // namespace sprt::crash::macos
