// SPDX-License-Identifier: MIT

#define __SPRT_BUILD 1
#include "SPRuntimeCrash.h"

#if SPRT_LINUX
#include <features.h>
#endif

#if SPRT_LINUX && defined(__GLIBC__) \
		&& (__SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64 || __SPRT_ARCH_ID == __SPRT_ARCH_ID_AARCH64)
#define SPRT_NATIVE_CRASH 1
#include <sprt/runtime/minidump.h>
#include <sprt/runtime/filesystem/lookup.h>
#include <sprt/runtime/log.h>
#include <sprt/runtime/string.h>
#include <sprt/runtime/unicode.h>
#include <sprt/cxx/algorithm>
#include <sprt/cxx/atomic>

#include <errno.h>
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
#endif

namespace sprt {
namespace {

constexpr StringView Role = "--sprt-internal=crash-collector";

#if SPRT_NATIVE_CRASH
using namespace crash;
using Text = __malloc_string;
template <class T>
using Vector = __malloc_vector<T>;

constexpr int ServiceFd = 198;
constexpr int DirectoryFd = 199;
constexpr int Signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
constexpr uint32_t Protocol = 0x5350'0101;
constexpr size_t MaxStack = 64 * 1'024;
constexpr size_t MaxThreads = 256;
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
constexpr auto NativeArchitecture = Architecture::X86_64;
#else
constexpr auto NativeArchitecture = Architecture::Arm64;
#endif

struct Setup {
	uint32_t version = Protocol;
	pid_t parent = 0;
	uint64_t maxBytes = 0;
	uint32_t timeoutMs = 0;
	char name[64]{};
};
struct Fault {
	uint32_t version = Protocol;
	pid_t thread = 0;
	int signal = 0;
	int code = 0;
	uint64_t address = 0;
	Registers regs{};
};
struct State {
	bool entry = false;
	bool enabled = false;
	bool permitted = false;
	pid_t owner = 0;
	pid_t helper = 0;
	int channel = -1;
	int pidfd = -1;
	int directory = -1;
	int emergency = -1;
	Setup setup{};
	char emergencyName[80]{};
	char collectorName[80]{};
	char finalName[80]{};
	struct sigaction previous[sizeof(Signals) / sizeof(Signals[0])]{};
	atomic<int> first{0};
	atomic<int64_t> deadline{0};
	atomic<bool> done{false};
	atomic<bool> armed{false};
};
State s_state;
static_assert(atomic<int>::is_always_lock_free && atomic<bool>::is_always_lock_free
		&& atomic<int64_t>::is_always_lock_free);

int64_t nowMs() {
	timespec time{};
	::clock_gettime(CLOCK_MONOTONIC, &time);
	return int64_t(time.tv_sec) * 1'000 + time.tv_nsec / 1'000'000;
}

bool waitReadable(int fd, int64_t deadline) {
	for (;;) {
		auto remaining = deadline - nowMs();
		if (remaining <= 0) {
			return false;
		}
		pollfd item{fd, POLLIN, 0};
		auto ret = ::poll(&item, 1, int(remaining));
		if (ret > 0) {
			return (item.revents & POLLIN) != 0;
		}
		if (ret == 0 || errno != EINTR) {
			return false;
		}
	}
}

template <class T>
bool sendPacket(int fd, const T &data) {
	return ::send(fd, &data, sizeof(data), MSG_NOSIGNAL) == sizeof(data);
}

template <class T>
bool receivePacket(int fd, T &data) {
	return ::recv(fd, &data, sizeof(data), MSG_TRUNC) == sizeof(data);
}

void closeFd(int &fd) {
	if (fd >= 0) {
		::close(fd);
		fd = -1;
	}
}

void stopHelper() {
	closeFd(s_state.channel);
	if (s_state.pidfd >= 0) {
		auto deadline = nowMs() + 250;
		if (!waitReadable(s_state.pidfd, deadline)) {
			::syscall(SYS_pidfd_send_signal, s_state.pidfd, SIGKILL, nullptr, 0);
		}
	}
	if (s_state.helper > 0) {
		// Also tolerate applications that arrange to reap all their own children.
		const auto deadline = nowMs() + 250;
		do {
			auto result = ::waitpid(s_state.helper, nullptr, WNOHANG);
			if (result == s_state.helper || (result < 0 && errno != EINTR)) {
				break;
			}
			timespec delay{0, 1'000'000};
			::nanosleep(&delay, nullptr);
		} while (nowMs() < deadline);
		s_state.helper = 0;
	}
	closeFd(s_state.pidfd);
	if (s_state.permitted) {
		::prctl(PR_SET_PTRACER, 0UL, 0UL, 0UL, 0UL);
		s_state.permitted = false;
	}
}

bool spawnSelf() {
	int pair[2];
	if (!s_state.entry
			|| ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair) != 0) {
		return false;
	}
	auto child = ::fcntl(pair[1], F_DUPFD_CLOEXEC, DirectoryFd + 1);
	auto dir = ::fcntl(s_state.directory, F_DUPFD_CLOEXEC, DirectoryFd + 1);
	closeFd(pair[1]);
	posix_spawn_file_actions_t actions;
	auto error = ::posix_spawn_file_actions_init(&actions);
	if (!error) {
		if (child < 0 || dir < 0
				|| ::posix_spawn_file_actions_adddup2(&actions, child, ServiceFd) != 0
				|| ::posix_spawn_file_actions_adddup2(&actions, dir, DirectoryFd) != 0) {
			error = EINVAL;
		} else {
			char name[] = "/proc/self/exe";
			char role[] = "--sprt-internal=crash-collector";
			char *argv[] = {name, role, nullptr};
			error = ::posix_spawn(&s_state.helper, name, &actions, nullptr, argv, environ);
		}
		::posix_spawn_file_actions_destroy(&actions);
	}
	closeFd(child);
	closeFd(dir);
	if (error) {
		closeFd(pair[0]);
		return false;
	}

	s_state.channel = pair[0];
	s_state.pidfd = int(::syscall(SYS_pidfd_open, s_state.helper, 0));
	if (s_state.pidfd < 0) {
		stopHelper();
		return false;
	}
	s_state.permitted =
			::prctl(PR_SET_PTRACER, static_cast<unsigned long>(s_state.helper), 0UL, 0UL, 0UL) == 0;
	uint32_t ack = 0;
	if (!sendPacket(s_state.channel, s_state.setup)
			|| !waitReadable(s_state.channel, nowMs() + s_state.setup.timeoutMs)
			|| !receivePacket(s_state.channel, ack) || ack != Protocol) {
		stopHelper();
		return false;
	}
	return true;
}

struct Output {
	int fd;
	uint64_t maxBytes;
	bool emergency = false;
};

bool writeDump(void *opaque, uint64_t offset, const uint8_t *data, size_t size) {
	auto &out = *static_cast<Output *>(opaque);
	if (offset > out.maxBytes || size > out.maxBytes - offset) {
		return false;
	}
	for (unsigned attempts = 0; size && attempts < 8; ++attempts) {
		auto written = ::pwrite(out.fd, data, size, off_t(offset));
		if (written < 0) {
			if (errno == EINTR && !out.emergency) {
				continue;
			}
			return false;
		}
		if (written == 0) {
			return false;
		}
		offset += written;
		data += written;
		size -= written;
	}
	return size == 0;
}

bool publish(int dir, const char *temporary, const char *final) {
	return ::syscall(SYS_renameat2, dir, temporary, dir, final, RENAME_NOREPLACE) == 0;
}

Snapshot snapshotFor(const Fault &fault, Thread &thread, uint64_t (&parameters)[2]) {
	thread.id = uint32_t(fault.thread);
	thread.registers = fault.regs;
	parameters[0] = uint64_t(int64_t(fault.code));
	parameters[1] = fault.address;
	Snapshot snapshot;
	snapshot.architecture = NativeArchitecture;
	snapshot.exception = {thread.id, uint32_t(fault.signal), fault.regs.pc, {parameters, 2}};
	snapshot.threads = {&thread, 1};
	return snapshot;
}

Registers registersFromSignal(const ucontext_t &context) {
	Registers result{};
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
	const auto &g = context.uc_mcontext.gregs;
	const int indices[] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
		REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
	for (size_t i = 0; i < 16; ++i) { result.integer[i] = g[indices[i]]; }
	result.pc = g[REG_RIP];
	result.sp = g[REG_RSP];
	result.flags = uint32_t(g[REG_EFL]);
	result.codeSegment = uint16_t(g[REG_CSGSFS]);
#else
	for (size_t i = 0; i < 31; ++i) { result.integer[i] = context.uc_mcontext.regs[i]; }
	result.pc = context.uc_mcontext.pc;
	result.sp = context.uc_mcontext.sp;
	result.flags = uint32_t(context.uc_mcontext.pstate);
#endif
	return result;
}

void fatalSignal(int signal, siginfo_t *info, void *ucontext) {
	auto savedErrno = errno;
	auto tid = int(::syscall(SYS_gettid));
	int empty = 0;
	if (s_state.armed.load(memory_order_acquire) && ::getpid() == s_state.owner
			&& s_state.first.compare_exchange_strong(empty, tid, memory_order_acq_rel)) {
		const auto deadline = nowMs() + s_state.setup.timeoutMs;
		s_state.deadline.store(deadline, memory_order_release);
		Fault fault{};
		fault.thread = tid;
		fault.signal = signal;
		fault.code = info->si_code;
		if (info->si_code > 0 && signal != SIGABRT) {
			fault.address = reinterpret_cast<uintptr_t>(info->si_addr);
		}
		fault.regs = registersFromSignal(*static_cast<const ucontext_t *>(ucontext));

		int reply = 0;
		if (s_state.channel >= 0 && sendPacket(s_state.channel, fault)) {
			if (!waitReadable(s_state.channel, deadline)
					|| !receivePacket(s_state.channel, reply)) {
				::syscall(SYS_pidfd_send_signal, s_state.pidfd, SIGKILL, nullptr, 0);
			}
		}
		if (reply != 1) {
			Thread thread{};
			uint64_t parameters[2];
			auto snapshot = snapshotFor(fault, thread, parameters);
			snapshot.coverage = Coverage::Emergency;
			snapshot.coverageReason = "collector unavailable";
			Output output{s_state.emergency, s_state.setup.maxBytes, true};
			if (writeMinidump(snapshot, {}, {&output, writeDump})) {
				publish(s_state.directory, s_state.emergencyName, s_state.finalName);
			}
			::unlinkat(s_state.directory, s_state.emergencyName, 0);
			::unlinkat(s_state.directory, s_state.collectorName, 0);
		}
		if (s_state.helper > 0) {
			const auto reapUntil = nowMs() + 50;
			do {
				auto result = ::waitpid(s_state.helper, nullptr, WNOHANG);
				if (result == s_state.helper || (result < 0 && errno != EINTR)) {
					break;
				}
				timespec interval{0, 1'000'000};
				::nanosleep(&interval, nullptr);
			} while (nowMs() < reapUntil);
		}
		s_state.done.store(true, memory_order_release);
	} else if (empty && empty != tid) {
		const auto observed = nowMs();
		while (!s_state.done.load(memory_order_acquire)) {
			auto deadline = s_state.deadline.load(memory_order_acquire);
			if (nowMs() >= (deadline ? deadline + 50 : observed + 50)) {
				break;
			}
			timespec interval{0, 1'000'000};
			::nanosleep(&interval, nullptr);
		}
	}
	for (size_t i = 0; i < sizeof(Signals) / sizeof(Signals[0]); ++i) {
		if (Signals[i] == signal) {
			::sigaction(signal, &s_state.previous[i], nullptr);
			break;
		}
	}
	if (info->si_code <= 0 || signal == SIGABRT) {
		::syscall(SYS_tgkill, ::getpid(), tid, signal);
	}
	errno = savedErrno;
}

struct Mapping {
	uint64_t start;
	uint64_t end;
	uint64_t offset;
	bool readable;
	Text path;
};

Vector<Mapping> readMaps(pid_t pid) {
	char filename[64];
	::snprintf(filename, sizeof(filename), "/proc/%d/maps", pid);
	auto file = ::fopen(filename, "re");
	Vector<Mapping> result;
	if (!file) {
		return result;
	}
	char *line = nullptr;
	size_t capacity = 0;
	while (::getline(&line, &capacity, file) > 0 && result.size() < 65'536) {
		unsigned long long start = 0, end = 0, offset = 0;
		char mode[5]{};
		int prefix = 0;
		if (::sscanf(line, "%llx-%llx %4s %llx %*s %*s %n", &start, &end, mode, &offset, &prefix)
						!= 4
				|| !prefix || start >= end) {
			continue;
		}
		StringView path(line + prefix);
		if (!path.empty() && path.back() == '\n') {
			path = path.sub(0, path.size() - 1);
		}
		result.emplace_back(
				Mapping{start, end, offset, mode[0] == 'r', Text(path.data(), path.size())});
	}
	::free(line);
	::fclose(file);
	return result;
}

bool readProcess(void *opaque, uint64_t address, uint8_t *data, size_t size) {
	auto pid = *static_cast<const pid_t *>(opaque);
	iovec local{data, size};
	iovec remote{reinterpret_cast<void *>(address), size};
	return ::process_vm_readv(pid, &local, 1, &remote, 1, 0) == ssize_t(size);
}

Vector<pid_t> readThreads(pid_t pid) {
	char path[64];
	::snprintf(path, sizeof(path), "/proc/%d/task", pid);
	Vector<pid_t> result;
	if (auto dir = ::opendir(path)) {
		while (auto entry = ::readdir(dir)) {
			char *end = nullptr;
			auto tid = ::strtol(entry->d_name, &end, 10);
			if (tid > 0 && *end == '\0') {
				result.emplace_back(pid_t(tid));
			}
			if (result.size() > MaxThreads) {
				break;
			}
		}
		::closedir(dir);
	}
	return result;
}

bool stopThread(pid_t tid, int64_t deadline, int &pending, bool &attached) {
	if (::ptrace(PTRACE_SEIZE, tid, nullptr, nullptr) != 0) {
		return false;
	}
	attached = true;
	if (::ptrace(PTRACE_INTERRUPT, tid, nullptr, nullptr) != 0) {
		return false;
	}
	while (nowMs() < deadline) {
		int status = 0;
		auto ret = ::waitpid(tid, &status, __WALL | WNOHANG);
		if (ret == tid && WIFSTOPPED(status)) {
			pending = (unsigned(status) >> 16) == 0 ? WSTOPSIG(status) : 0;
			return true;
		}
		if (ret == tid || (ret < 0 && errno != EINTR)) {
			return false;
		}
		timespec delay{0, 1'000'000};
		::nanosleep(&delay, nullptr);
	}
	return false;
}

bool readRegisters(pid_t tid, Registers &out) {
#if __SPRT_ARCH_ID == __SPRT_ARCH_ID_X86_64
	// Linux x86-64 NT_PRSTATUS order from struct user_regs_struct.
	uint64_t g[27]{};
	iovec buf{g, sizeof(g)};
	if (::ptrace(PTRACE_GETREGSET, tid, uintptr_t(NT_PRSTATUS), &buf) != 0
			|| buf.iov_len < sizeof(g)) {
		return false;
	}
	const int indices[] = {10, 11, 12, 5, 19, 4, 13, 14, 9, 8, 7, 6, 3, 2, 1, 0};
	for (size_t i = 0; i < 16; ++i) { out.integer[i] = g[indices[i]]; }
	out.pc = g[16];
	out.sp = g[19];
	out.flags = uint32_t(g[18]);
	out.codeSegment = uint16_t(g[17]);
	out.stackSegment = uint16_t(g[20]);
#else
	uint64_t g[34]{};
	iovec buf{g, sizeof(g)};
	if (::ptrace(PTRACE_GETREGSET, tid, uintptr_t(NT_PRSTATUS), &buf) != 0
			|| buf.iov_len < sizeof(g)) {
		return false;
	}
	for (size_t i = 0; i < 31; ++i) { out.integer[i] = g[i]; }
	out.sp = g[31];
	out.pc = g[32];
	out.flags = uint32_t(g[33]);
#endif
	return true;
}

struct ModuleData {
	Module module;
	Vector<char16_t> path;
	Vector<uint8_t> id;
};

// Read ELF metadata from the snapshot rather than reopening a possibly replaced pathname.
void readModule(pid_t &pid, const Mapping &map, ModuleData &out) {
	Elf64_Ehdr header{};
	if (!readProcess(&pid, map.start, reinterpret_cast<uint8_t *>(&header), sizeof(header))
			|| header.e_ident[0] != ELFMAG0 || header.e_ident[1] != ELFMAG1
			|| header.e_ident[2] != ELFMAG2 || header.e_ident[3] != ELFMAG3
			|| header.e_ident[EI_CLASS] != ELFCLASS64 || header.e_ident[EI_DATA] != ELFDATA2LSB
			|| header.e_phentsize != sizeof(Elf64_Phdr) || !header.e_phnum || header.e_phnum > 128
			|| header.e_phoff > map.end - map.start
			|| uint64_t(header.e_phnum) * sizeof(Elf64_Phdr)
					> map.end - map.start - header.e_phoff) {
		return;
	}
	Vector<Elf64_Phdr> segments(header.e_phnum);
	if (!readProcess(&pid, map.start + header.e_phoff, reinterpret_cast<uint8_t *>(segments.data()),
				segments.size() * sizeof(Elf64_Phdr))) {
		return;
	}
	uint64_t load = 0, end = 0;
	bool found = false;
	for (const auto &p : segments) {
		if (p.p_type != PT_LOAD || p.p_vaddr > UINT64_MAX - p.p_memsz) {
			continue;
		}
		if (p.p_offset == 0 && p.p_vaddr <= map.start && !found) {
			load = map.start - p.p_vaddr;
			found = true;
		}
		end = max(end, p.p_vaddr + p.p_memsz);
	}
	if (!found || end > UINT64_MAX - load || load + end <= map.start
			|| load + end - map.start > UINT32_MAX) {
		return;
	}
	out.module.base = map.start;
	out.module.size = uint32_t(load + end - map.start);
	for (const auto &p : segments) {
		if (p.p_type != PT_NOTE || p.p_memsz < sizeof(Elf64_Nhdr) || p.p_memsz > 4'096
				|| p.p_vaddr > UINT64_MAX - load) {
			continue;
		}
		Vector<uint8_t> bytes(p.p_memsz);
		if (!readProcess(&pid, load + p.p_vaddr, bytes.data(), bytes.size())) {
			continue;
		}
		for (size_t i = 0; i + sizeof(Elf64_Nhdr) <= bytes.size();) {
			Elf64_Nhdr note{};
			__builtin_memcpy(&note, bytes.data() + i, sizeof(note));
			i += sizeof(note);
			auto nameSize = (uint64_t(note.n_namesz) + 3) & ~uint64_t(3);
			auto descSize = (uint64_t(note.n_descsz) + 3) & ~uint64_t(3);
			if (nameSize + descSize > bytes.size() - i) {
				break;
			}
			if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 && note.n_descsz
					&& note.n_descsz <= 64 && __builtin_memcmp(bytes.data() + i, "GNU", 4) == 0) {
				out.id = {0x4c, 0x45, 0x70, 0x42};
				out.id.insert(out.id.end(), bytes.data() + i + nameSize,
						bytes.data() + i + nameSize + note.n_descsz);
				return;
			}
			i += nameSize + descSize;
		}
	}
}

struct Stopped {
	pid_t tid;
	int pending;
};

bool collect(const Setup &setup, const Fault &fault) {
	auto deadline = nowMs() + setup.timeoutMs;
	auto pid = setup.parent;
	Thread first{};
	uint64_t parameters[2];
	auto snapshot = snapshotFor(fault, first, parameters);
	Vector<Thread> threads{first};
	Vector<Stopped> stopped;
	Vector<pid_t> visited{fault.thread};
	bool partial = false;

	for (int round = 0; round < 2; ++round) {
		auto ids = readThreads(pid);
		if (ids.empty()) {
			partial = true;
		}
		for (auto tid : ids) {
			if (sprt::find(visited.begin(), visited.end(), tid) != visited.end()) {
				continue;
			}
			if (visited.size() >= MaxThreads || nowMs() >= deadline) {
				partial = true;
				break;
			}
			visited.emplace_back(tid);
			int pending = 0;
			bool attached = false;
			if (!stopThread(tid, deadline, pending, attached)) {
				partial = true;
				if (attached) {
					stopped.emplace_back(Stopped{tid, 0});
				}
				continue;
			}
			stopped.emplace_back(Stopped{tid, pending});
			Thread thread{};
			thread.id = uint32_t(tid);
			if (readRegisters(tid, thread.registers)) {
				threads.emplace_back(thread);
			} else {
				partial = true;
			}
		}
	}

	auto maps = readMaps(pid);
	Vector<ModuleData> moduleData;
	Vector<Module> modules;
	uint64_t remaining = setup.maxBytes;
	const uint64_t fixed = 4'096 + threads.size() * 1'400;
	remaining = remaining > fixed ? remaining - fixed : 0;
	for (const auto &map : maps) {
		if (!map.readable || map.offset || map.path.empty() || map.path.front() != '/') {
			continue;
		}
		if (nowMs() >= deadline || map.path.size() > 2'048
				|| remaining < 120 + map.path.size() * 2 + 68) {
			partial = true;
			break;
		}
		ModuleData data;
		readModule(pid, map, data);
		if (data.module.size) {
			auto text = StringView(map.path);
			while (!text.empty()) {
				uint8_t consumed = 0;
				auto c = unicode::utf8Decode32(text.data(), text.size(), consumed);
				unicode::utf16EncodeCb([&](char16_t v) { data.path.emplace_back(v); }, c);
				text += consumed ? consumed : 1;
			}
			remaining -= 120 + map.path.size() * 2 + 68;
			moduleData.emplace_back(sprt::move(data));
		}
	}
	for (auto &data : moduleData) {
		data.module.name = data.path;
		data.module.codeView = {data.id.data(), data.id.size()};
		modules.emplace_back(data.module);
	}

	struct StackBytes {
		uint64_t address;
		Vector<uint8_t> bytes;
	};
	Vector<StackBytes> stacks;
	for (auto &thread : threads) {
		for (const auto &map : maps) {
			auto sp = thread.registers.sp;
			if (!map.readable || sp < map.start || sp >= map.end) {
				continue;
			}
			auto start = sp;
			if (NativeArchitecture == Architecture::X86_64) {
				start -= min(sp - map.start, uint64_t(128));
			}
			auto size = min(min(uint64_t(MaxStack), map.end - start), remaining);
			if (size && nowMs() < deadline) {
				StackBytes bytes{start, Vector<uint8_t>(size)};
				if (readProcess(&pid, start, bytes.bytes.data(), size)) {
					thread.stack = {start, size};
					stacks.emplace_back(sprt::move(bytes));
					remaining -= size;
				}
			}
			break;
		}
		if (!thread.stack.size) {
			partial = true;
		}
	}
	for (auto it = stopped.rbegin(); it != stopped.rend(); ++it) {
		if (::ptrace(PTRACE_DETACH, it->tid, nullptr, uintptr_t(it->pending)) != 0) {
			// Exiting the service also releases any tracee still attached.
			partial = true;
		}
	}
	snapshot.threads = threads;
	snapshot.modules = modules;
	if (threads.size() == 1 && !threads.front().stack.size && modules.empty()) {
		snapshot.coverage = Coverage::Emergency;
		snapshot.coverageReason = "process inspection unavailable";
	} else if (partial) {
		snapshot.coverage = Coverage::Partial;
		snapshot.coverageReason = "thread, stack or module coverage incomplete";
	}
	snapshot.timestamp = uint32_t(::time(nullptr));
	char temporary[80], final[80];
	::snprintf(temporary, sizeof(temporary), "%s.collector.part", setup.name);
	::snprintf(final, sizeof(final), "%s.dmp", setup.name);
	auto fd = ::openat(DirectoryFd, temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0) {
		return false;
	}
	Output output{fd, setup.maxBytes};
	auto read = +[](void *data, uint64_t address, uint8_t *out, size_t size) {
		for (auto &entry : *static_cast<Vector<StackBytes> *>(data)) {
			if (address >= entry.address && address - entry.address <= entry.bytes.size()
					&& size <= entry.bytes.size() - (address - entry.address)) {
				__builtin_memcpy(out, entry.bytes.data() + address - entry.address, size);
				return true;
			}
		}
		return false;
	};
	bool written = writeMinidump(snapshot, {&stacks, read}, {&output, writeDump});
	written = ::close(fd) == 0 && written && publish(DirectoryFd, temporary, final);
	if (!written) {
		::unlinkat(DirectoryFd, temporary, 0);
	}
	return written;
}

void closeInheritedDescriptors() {
	if (auto directory = ::opendir("/proc/self/fd")) {
		auto listing = ::dirfd(directory);
		while (auto entry = ::readdir(directory)) {
			char *end = nullptr;
			auto fd = ::strtol(entry->d_name, &end, 10);
			if (!*end && fd > STDERR_FILENO && fd != ServiceFd && fd != DirectoryFd
					&& fd != listing) {
				::close(int(fd));
			}
		}
		::closedir(directory);
	}
}

int runCollector() {
	ucred cred{};
	socklen_t size = sizeof(cred);
	struct stat type{};
	if (::getsockopt(ServiceFd, SOL_SOCKET, SO_PEERCRED, &cred, &size) != 0
			|| cred.pid != ::getppid() || cred.uid != ::getuid() || ::fstat(DirectoryFd, &type) != 0
			|| !S_ISDIR(type.st_mode) || type.st_uid != cred.uid || (type.st_mode & 0077)
			|| ::prctl(PR_SET_PDEATHSIG, static_cast<unsigned long>(SIGKILL), 0UL, 0UL, 0UL) != 0
			|| cred.pid != ::getppid()) {
		return 2;
	}
	closeInheritedDescriptors();
	::fcntl(ServiceFd, F_SETFD, FD_CLOEXEC);
	::fcntl(DirectoryFd, F_SETFD, FD_CLOEXEC);
	Setup setup{};
	if (!waitReadable(ServiceFd, nowMs() + 10'000) || !receivePacket(ServiceFd, setup)
			|| setup.version != Protocol || setup.parent != cred.pid || setup.maxBytes < 4'096
			|| setup.maxBytes > UINT32_MAX || setup.timeoutMs < 50 || setup.timeoutMs > 60'000
			|| !setup.name[0] || setup.name[sizeof(setup.name) - 1]) {
		return 2;
	}
	for (size_t i = 0; setup.name[i]; ++i) {
		auto c = setup.name[i];
		if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f') && c != '-') {
			return 2;
		}
	}
	if (!sendPacket(ServiceFd, Protocol)) {
		return 2;
	}
	pollfd item{ServiceFd, POLLIN, 0};
	int waitResult;
	do { waitResult = ::poll(&item, 1, -1); } while (waitResult < 0 && errno == EINTR);
	if (waitResult <= 0 || !(item.revents & POLLIN)) {
		return 0;
	}
	Fault fault{};
	if (!receivePacket(ServiceFd, fault) || fault.version != Protocol || fault.thread <= 0
			|| ::getppid() != setup.parent) {
		return 2;
	}
	auto result = int(collect(setup, fault));
	char unused[80];
	::snprintf(unused, sizeof(unused), "%s.emergency.part", setup.name);
	if (result) {
		::unlinkat(DirectoryFd, unused, 0);
	}
	sendPacket(ServiceFd, result);
	return result ? 0 : 1;
}

void warn(StringView message) { oslog::vpwarn(__SPRT_LOCATION, "crash-dump", message); }

uint64_t numericEnvironment(const char *key, uint64_t base, uint64_t low, uint64_t high) {
	if (auto value = ::secure_getenv(key)) {
		char *end = nullptr;
		errno = 0;
		auto n = ::strtoull(value, &end, 10);
		if (value[0] >= '0' && value[0] <= '9' && !*end && !errno && n >= low && n <= high) {
			return n;
		}
		oslog::vpwarn(__SPRT_LOCATION, "crash-dump", "Invalid environment setting: ", key);
	}
	return base;
}

bool openDirectory(const Text &path) {
	::mkdir(path.c_str(), 0700);
	auto fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	struct stat info{};
	if (::fstat(fd, &info) != 0 || info.st_uid != ::geteuid() || (info.st_mode & 0077)) {
		::close(fd);
		return false;
	}
	s_state.directory = fd;
	return true;
}

void releaseCapture() {
	stopHelper();
	if (s_state.directory >= 0) {
		if (s_state.emergency >= 0) {
			::unlinkat(s_state.directory, s_state.emergencyName, 0);
		}
	}
	closeFd(s_state.emergency);
	closeFd(s_state.directory);
	crash::setThreadStacksEnabled(false);
	unregisterCrashThread();
}
#endif

} // namespace

bool tryRunSelfRole(int argc, const char *const argv[], int &resultCode) {
	if (argc > 1 && argv && StringView(argv[1]) == Role) {
#if SPRT_NATIVE_CRASH
		if (argc == 2) {
			::_exit(runCollector());
		}
		resultCode = 2;
#else
		resultCode = 2;
#endif
		return true;
	}
#if SPRT_NATIVE_CRASH
	if (argc > 0 && argv) {
		s_state.entry = true;
	}
#endif
	return false;
}

namespace crash {

void initializeCapture(const CrashConfig &config) {
#if SPRT_NATIVE_CRASH
	if (::getauxval(AT_SECURE)) {
		return;
	}
	auto mode = config.mode;
	if (auto raw = ::secure_getenv("SPRT_CRASH_DUMP_MODE")) {
		StringView value(raw);
		if (value == "off") {
			mode = CrashDumpMode::Off;
		} else if (value == "mini") {
			mode = CrashDumpMode::Mini;
		} else if (value == "full") {
			mode = CrashDumpMode::Full;
		} else {
			warn("Invalid SPRT_CRASH_DUMP_MODE");
		}
	}
	if (mode == CrashDumpMode::Off) {
		return;
	}
	if (mode == CrashDumpMode::Full) {
		warn("Full capture is unavailable; using mini");
	}

	StringView directory = config.directory;
	if (auto raw = ::secure_getenv("SPRT_CRASH_DUMP_DIR")) {
		if (raw[0] == '/') {
			directory = raw;
		} else {
			warn("Invalid SPRT_CRASH_DUMP_DIR");
		}
	}
	if (directory.empty()) {
		using namespace filesystem;
		enumeratePaths(LocationCategory::AppData, LookupFlags::Writable,
				[&](const LocationInfo &location, StringView) {
			if (location.path.empty() || location.path.front() != '/'
					|| location.interface != getDefaultInterface()) {
				return true;
			}
			Text path(location.path.data(), location.path.size());
			for (size_t i = 1; i < path.size(); ++i) {
				if (path[i] == '/') {
					path[i] = 0;
					::mkdir(path.c_str(), 0700);
					path[i] = '/';
				}
			}
			::mkdir(path.c_str(), 0700);
			path.append("/crash-dumps");
			return !openDirectory(path);
		});
	} else if (directory.front() == '/') {
		openDirectory(Text(directory.data(), directory.size()));
	}
	if (s_state.directory < 0) {
		warn("Cannot open private dump directory");
		return;
	}

	s_state.owner = ::getpid();
	s_state.setup.parent = s_state.owner;
	s_state.setup.maxBytes = numericEnvironment("SPRT_CRASH_DUMP_MAX_BYTES",
			config.maxBytes >= 4'096 && config.maxBytes <= UINT32_MAX ? config.maxBytes
																	  : 8 * 1'024 * 1'024,
			4'096, UINT32_MAX);
	s_state.setup.timeoutMs = uint32_t(numericEnvironment("SPRT_CRASH_DUMP_TIMEOUT_MS",
			config.timeoutMs >= 50 && config.timeoutMs <= 60'000 ? config.timeoutMs : 2'000, 50,
			60'000));
	unsigned long long token = 0;
	if (::getrandom(&token, sizeof(token), 0) != sizeof(token)) {
		warn("Cannot generate dump name");
		releaseCapture();
		return;
	}
	::snprintf(s_state.setup.name, sizeof(s_state.setup.name), "%x-%llx", unsigned(s_state.owner),
			token);
	::snprintf(s_state.emergencyName, sizeof(s_state.emergencyName), "%s.emergency.part",
			s_state.setup.name);
	::snprintf(s_state.collectorName, sizeof(s_state.collectorName), "%s.collector.part",
			s_state.setup.name);
	::snprintf(s_state.finalName, sizeof(s_state.finalName), "%s.dmp", s_state.setup.name);
	s_state.emergency = ::openat(s_state.directory, s_state.emergencyName,
			O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (s_state.emergency < 0) {
		warn("Cannot prepare emergency dump");
		releaseCapture();
		return;
	}
	if (!spawnSelf()) {
		warn("Collector unavailable; using emergency capture");
	}
	setThreadStacksEnabled(true);
	if (!registerCrashThread()) {
		warn("Cannot prepare alternate signal stack");
		releaseCapture();
		return;
	}

	s_state.first.store(0, memory_order_relaxed);
	s_state.deadline.store(0, memory_order_relaxed);
	s_state.done.store(false, memory_order_relaxed);
	struct sigaction action{};
	action.sa_sigaction = fatalSignal;
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;
	::sigemptyset(&action.sa_mask);
	for (auto signal : Signals) { ::sigaddset(&action.sa_mask, signal); }
	size_t count = 0;
	for (auto signal : Signals) {
		if (::sigaction(signal, &action, &s_state.previous[count]) != 0) {
			break;
		}
		++count;
	}
	if (count != sizeof(Signals) / sizeof(Signals[0])) {
		while (count) {
			--count;
			::sigaction(Signals[count], &s_state.previous[count], nullptr);
		}
		warn("Cannot install crash handlers");
		releaseCapture();
		return;
	}
	s_state.enabled = true;
	s_state.armed.store(true, memory_order_release);
#endif
}

void terminateCapture() {
#if SPRT_NATIVE_CRASH
	if (!s_state.enabled) {
		return;
	}
	s_state.armed.store(false, memory_order_release);
	for (size_t i = 0; i < sizeof(Signals) / sizeof(Signals[0]); ++i) {
		struct sigaction current{};
		if (::sigaction(Signals[i], nullptr, &current) == 0 && (current.sa_flags & SA_SIGINFO)
				&& current.sa_sigaction == fatalSignal) {
			::sigaction(Signals[i], &s_state.previous[i], nullptr);
		}
	}
	s_state.enabled = false;
	releaseCapture();
#endif
}

} // namespace crash
} // namespace sprt
