// SPDX-License-Identifier: MIT

constexpr size_t LocalStack = 32 * 1'024;
constexpr size_t LocalModuleLimit = 512;

struct AndroidSlot {
	atomic<int> target{0};
	atomic<int> ready{0};
	Registers registers;
};

struct AndroidLocal {
	int channel[2]{-1, -1};
	int output = -1;
	pthread_t worker{};
	bool started = false;
	bool ownsSignal = false;
	struct sigaction previous{};
	atomic<int> round{0};
	atomic<int> released{1};
	atomic<int> workerTid{0};
	atomic<int64_t> until{0};
	AndroidSlot slots[crash::AndroidThreadLimit];
	Thread threads[crash::AndroidThreadLimit + 1]{};
	uint8_t stacks[crash::AndroidThreadLimit + 1][LocalStack]{};
	Module modules[LocalModuleLimit]{};
	char16_t paths[LocalModuleLimit][512]{};
	uint8_t buildIds[LocalModuleLimit][68]{};
	size_t moduleCount = 0;
	bool incompleteModules = false;
};

AndroidLocal s_android;

void androidThreadSignal(int, siginfo_t *info, void *context) {
	auto &local = s_android;
	const int saved = errno;
	const int round = local.round.load(memory_order_acquire);
	if (round && info && info->si_code == SI_QUEUE && info->si_pid == s_state.owner
			&& info->si_value.sival_int == round) {
		auto tid = int(::syscall(SYS_gettid));
		for (auto &slot : local.slots) {
			if (slot.target.load(memory_order_acquire) != tid) {
				continue;
			}
			slot.registers = registersFromSignal(*static_cast<const ucontext_t *>(context));
			slot.ready.store(1, memory_order_release);
			const auto until = local.until.load(memory_order_relaxed);
			timespec at{time_t(until / 1'000), long(until % 1'000) * 1'000'000};
			while (!local.released.load(memory_order_acquire) && nowMs() < until) {
				::syscall(SYS_futex, &local.released, FUTEX_WAIT_BITSET_PRIVATE, 0, &at, nullptr,
						FUTEX_BITSET_MATCH_ANY);
			}
			break;
		}
	}
	errno = saved;
}

struct ModulePass {
	uintptr_t runtime;
	bool primary;
};

int androidModule(dl_phdr_info *info, size_t, void *data) {
	auto &local = s_android;
	const auto &pass = *static_cast<const ModulePass *>(data);
	StringView path(info->dlpi_name);
	if (path.empty() || path.ends_with(".oat") || path.ends_with(".odex")) {
		return 0;
	}
	uint64_t start = UINT64_MAX, end = 0;
	for (size_t i = 0; i < info->dlpi_phnum; ++i) {
		const auto &p = info->dlpi_phdr[i];
		if (p.p_type == PT_LOAD && p.p_memsz && p.p_memsz <= UINT64_MAX - p.p_vaddr) {
			start = min<uint64_t>(start, p.p_vaddr);
			end = max<uint64_t>(end, p.p_vaddr + p.p_memsz);
		}
	}
	if (end <= start || end - start > UINT32_MAX || end > UINT64_MAX - info->dlpi_addr) {
		return 0;
	}
	const auto base = info->dlpi_addr + start;
	const auto primary = pass.runtime >= base && pass.runtime - base < end - start;
	if (primary != pass.primary) {
		return 0;
	}
	if (local.moduleCount == LocalModuleLimit) {
		local.incompleteModules = true;
		return 1;
	}
	auto index = local.moduleCount++;
	auto &module = local.modules[index];
	module = {};
	module.base = base;
	module.size = uint32_t(end - start);

	size_t length = 0;
	while (!path.empty() && length + 2 < 512) {
		uint8_t consumed = 0;
		auto c = unicode::utf8Decode32(path.data(), path.size(), consumed);
		unicode::utf16EncodeCb([&](char16_t v) { local.paths[index][length++] = v; }, c);
		path += consumed ? consumed : 1;
	}
	local.incompleteModules |= !path.empty();
	module.name = {local.paths[index], length};

	for (size_t i = 0; i < info->dlpi_phnum; ++i) {
		const auto &p = info->dlpi_phdr[i];
		if (p.p_type != PT_NOTE || p.p_memsz > 65'536 || p.p_vaddr < start || p.p_vaddr > end
				|| p.p_memsz > end - p.p_vaddr) {
			continue;
		}
		bool mapped = false;
		for (size_t j = 0; j < info->dlpi_phnum; ++j) {
			const auto &load = info->dlpi_phdr[j];
			if (load.p_type == PT_LOAD && (load.p_flags & PF_R) && p.p_vaddr >= load.p_vaddr
					&& p.p_vaddr - load.p_vaddr <= load.p_memsz
					&& p.p_memsz <= load.p_memsz - (p.p_vaddr - load.p_vaddr)) {
				mapped = true;
				break;
			}
		}
		if (!mapped) {
			continue;
		}
		auto bytes = reinterpret_cast<const uint8_t *>(info->dlpi_addr + p.p_vaddr);
		for (size_t offset = 0; offset + sizeof(Elf64_Nhdr) <= p.p_memsz;) {
			Elf64_Nhdr note{};
			__builtin_memcpy(&note, bytes + offset, sizeof(note));
			offset += sizeof(note);
			auto name = (uint64_t(note.n_namesz) + 3) & ~uint64_t(3);
			auto desc = (uint64_t(note.n_descsz) + 3) & ~uint64_t(3);
			if (name + desc > p.p_memsz - offset) {
				break;
			}
			if (note.n_type == NT_GNU_BUILD_ID && note.n_namesz == 4 && note.n_descsz <= 64
					&& note.n_descsz && __builtin_memcmp(bytes + offset, "GNU", 4) == 0) {
				auto id = local.buildIds[index];
				__builtin_memcpy(id, "LEpB", 4);
				__builtin_memcpy(id + 4, bytes + offset + name, note.n_descsz);
				module.codeView = {id, size_t(note.n_descsz) + 4};
				return pass.primary ? 1 : 0;
			}
			offset += name + desc;
		}
	}
	return pass.primary ? 1 : 0;
}

void androidStack(size_t index, uint64_t &remaining) {
	auto &local = s_android;
	auto &thread = local.threads[index];
	auto size = size_t(min(uint64_t(LocalStack), remaining));
	if (!size || !thread.registers.sp) {
		return;
	}
	iovec to{local.stacks[index], size};
	iovec from{reinterpret_cast<void *>(thread.registers.sp), size};
	auto count = ::syscall(SYS_process_vm_readv, s_state.owner, &to, 1UL, &from, 1UL, 0UL);
	if (count > 0 && size_t(count) <= size) {
		thread.stack = {thread.registers.sp, uint64_t(count)};
		remaining -= count;
	}
}

bool androidMini(const Fault &fault) {
	auto &local = s_android;
	struct sigaction action{};
	bool cooperative = local.ownsSignal && ::sigaction(SIGURG, nullptr, &action) == 0
			&& (action.sa_flags & SA_SIGINFO) && action.sa_sigaction == androidThreadSignal;
	bool complete = cooperative && !local.incompleteModules;
	size_t count = 1, sent = 0;
	uint64_t parameters[2];
	auto snapshot = snapshotFor(fault, local.threads[0], parameters);
	const auto until =
			min(fault.deadline, nowMs() + min(int64_t(250), int64_t(s_state.setup.timeoutMs) / 2));
	local.until.store(until, memory_order_relaxed);
	int round = int(s_state.token & 0x7fff'ffff) | 1;
	local.released.store(0, memory_order_relaxed);
	local.round.store(round, memory_order_release);
	const auto registry = crash::androidCrashThreads();
	if (cooperative) {
		siginfo_t message{};
		message.si_signo = SIGURG;
		message.si_code = SI_QUEUE;
		message.si_pid = s_state.owner;
		message.si_uid = ::getuid();
		message.si_value.sival_int = round;
		for (size_t i = 0; i < crash::AndroidThreadLimit && nowMs() < until; ++i) {
			int tid = registry[i].load(memory_order_acquire);
			if (!tid || tid == fault.thread) {
				continue;
			}
			auto &slot = local.slots[sent];
			slot.ready.store(0, memory_order_relaxed);
			slot.target.store(tid, memory_order_release);
			if (::syscall(SYS_rt_tgsigqueueinfo, s_state.owner, tid, SIGURG, &message) == 0) {
				++sent;
			} else {
				slot.target.store(0, memory_order_release);
				complete = false;
			}
		}
	}
	auto remaining = min(s_state.setup.maxBytes, uint64_t(8) * 1'024 * 1'024);
	const auto metadata = uint64_t(4'096 + (sent + 1) * 1'450 + local.moduleCount * 1'220);
	remaining = remaining >= metadata ? remaining - metadata : 0;
	androidStack(0, remaining);
	size_t collected = 0;
	while (collected < sent && nowMs() < until) {
		for (size_t i = 0; i < sent && nowMs() < until; ++i) {
			auto &slot = local.slots[i];
			if (slot.ready.load(memory_order_acquire) != 1) {
				continue;
			}
			auto &thread = local.threads[count];
			thread = {};
			thread.id = uint32_t(slot.target.load(memory_order_relaxed));
			thread.registers = slot.registers;
			androidStack(count, remaining);
			complete &= thread.stack.size > 0;
			slot.ready.store(2, memory_order_relaxed);
			++collected;
			++count;
		}
		if (collected < sent) {
			timespec interval{0, 1'000'000};
			::nanosleep(&interval, nullptr);
		}
	}
	local.released.store(1, memory_order_release);
	::syscall(SYS_futex, &local.released, FUTEX_WAKE_PRIVATE, int(0x7fff'ffff), nullptr, nullptr,
			0);
	local.round.store(0, memory_order_release);
	snapshot.threads = {local.threads, count};
	snapshot.modules = {local.modules, local.moduleCount};
	snapshot.timestamp = uint32_t(::time(nullptr));
	complete &= collected == sent && local.threads[0].stack.size && local.moduleCount;
	if (!complete || s_state.setup.full) {
		snapshot.coverage = Coverage::Partial;
		snapshot.coverageReason = s_state.setup.full
				? "full: Android collector unavailable or incomplete"
				: "Android thread, stack or module coverage incomplete";
	}
	auto read = +[](void *data, uint64_t addr, uint8_t *bytes, size_t size) {
		auto &state = s_android;
		auto count = *static_cast<size_t *>(data);
		for (size_t i = 0; i < count; ++i) {
			auto range = state.threads[i].stack;
			if (range.size && addr >= range.address && addr - range.address <= range.size
					&& size <= range.size - (addr - range.address)) {
				__builtin_memcpy(bytes, state.stacks[i] + addr - range.address, size);
				return true;
			}
		}
		return false;
	};
	Output output{local.output, s_state.setup.maxBytes};
	return nowMs() < fault.deadline && writeMinidump(snapshot, {&count, read}, {&output, writeDump})
			&& publish(s_state.directory, s_state.localName, s_state.finalName);
}

void *androidWorker(void *) {
	auto &local = s_android;
	local.workerTid.store(int(::syscall(SYS_gettid)), memory_order_release);
	pollfd item{local.channel[1], POLLIN, 0};
	int result;
	do { result = ::poll(&item, 1, -1); } while (result < 0 && errno == EINTR);
	Fault fault{};
	if (result > 0 && (item.revents & POLLIN) && receivePacket(local.channel[1], fault)) {
		sendPacket(local.channel[1], androidMini(fault) ? 1 : 0);
	}
	return nullptr;
}

bool requestAndroidMini(const Fault &fault) {
	auto &local = s_android;
	int result = 0;
	return local.started && sendPacket(local.channel[0], fault)
			&& waitReadable(local.channel[0], fault.deadline)
			&& receivePacket(local.channel[0], result) && result == 1;
}

void initializeAndroidMini() {
	auto &local = s_android;
	local.moduleCount = 0;
	local.incompleteModules = false;
	ModulePass pass{reinterpret_cast<uintptr_t>(androidModule), true};
	::dl_iterate_phdr(androidModule, &pass);
	pass.primary = false;
	::dl_iterate_phdr(androidModule, &pass);
	local.output = ::openat(s_state.directory, s_state.localName,
			O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (local.output < 0
			|| ::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0,
					   local.channel)
					!= 0) {
		return;
	}
	struct sigaction action{};
	if (::sigaction(SIGURG, nullptr, &local.previous) == 0
			&& (local.previous.sa_handler == SIG_DFL || local.previous.sa_handler == SIG_IGN)) {
		action.sa_sigaction = androidThreadSignal;
		action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
		::sigemptyset(&action.sa_mask);
		local.ownsSignal = ::sigaction(SIGURG, &action, nullptr) == 0;
	}
	local.started = ::pthread_create(&local.worker, nullptr, androidWorker, nullptr) == 0;
}

void terminateAndroidMini() {
	auto &local = s_android;
	closeFd(local.channel[0]);
	if (local.started) {
		::pthread_join(local.worker, nullptr);
		local.started = false;
		local.workerTid.store(0, memory_order_relaxed);
	}
	closeFd(local.channel[1]);
	if (local.output >= 0) {
		::unlinkat(s_state.directory, s_state.localName, 0);
		closeFd(local.output);
	}
	if (local.ownsSignal) {
		struct sigaction action{};
		if (::sigaction(SIGURG, nullptr, &action) == 0 && (action.sa_flags & SA_SIGINFO)
				&& action.sa_sigaction == androidThreadSignal) {
			::sigaction(SIGURG, &local.previous, nullptr);
		}
		local.ownsSignal = false;
	}
}
