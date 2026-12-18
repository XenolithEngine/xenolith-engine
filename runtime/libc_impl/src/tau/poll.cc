// Poll waits on the module's I/O epoch. Local pipes advance the same epoch as streams and sockets.

#include "tau_fs.h"

#include <sprt/c/__sprt_errno.h>
#include <sprt/c/__sprt_fcntl.h>
#include <sprt/c/sys/__sprt_poll.h>
#include <sprt/c/cross/tau_sprt/sprt_tau.h>

namespace sprt {

static_assert(__SPRT_POLLIN == __SPRT_TAU_POLLIN && __SPRT_POLLOUT == __SPRT_TAU_POLLOUT
				&& __SPRT_POLLERR == __SPRT_TAU_POLLERR && __SPRT_POLLHUP == __SPRT_TAU_POLLHUP,
		"poll bits of sprt_tau.h are the libc's");

namespace {

unsigned pipeEpoch;

struct ReadinessEpoch {
	unsigned io = __sprt_tau_io_epoch();
	unsigned pipe = __atomic_load_n(&pipeEpoch, __ATOMIC_SEQ_CST);

	void wait(unsigned long long timeout) const {
		__sprt_tau_event_wait(&pipeEpoch, pipe, io, timeout);
	}
};

void notifyPipeProgress() {
	__atomic_add_fetch(&pipeEpoch, 1u, __ATOMIC_SEQ_CST);
	__sprt_tau_event_signal();
}

struct LocalPipe {
	static constexpr size_t Capacity = 4'096;
	mutex lock;
	size_t head = 0;
	size_t used = 0;
	bool reader = true;
	bool writer = true;
	char buffer[Capacity];
};

ssize_t pipeRead(__fd_slot *slot, void *buffer, size_t size, off64_t *offset, uint32_t) {
	if (offset) {
		return __tau_ret(-ESPIPE);
	}
	if (!size) {
		return 0;
	}
	auto &pipe = *static_cast<LocalPipe *>(slot->handle);
	for (;;) {
		const ReadinessEpoch epoch;
		unique_lock lock(pipe.lock);
		if (pipe.used) {
			const auto count = min(size, pipe.used);
			const auto first = min(count, LocalPipe::Capacity - pipe.head);
			memcpy(buffer, pipe.buffer + pipe.head, first);
			memcpy(static_cast<char *>(buffer) + first, pipe.buffer, count - first);
			pipe.head = (pipe.head + count) % LocalPipe::Capacity;
			pipe.used -= count;
			lock.unlock();
			notifyPipeProgress();
			return count;
		}
		if (!pipe.writer) {
			return 0;
		}
		if (slot->flags & __SPRT_O_NONBLOCK) {
			return __tau_ret(-EAGAIN);
		}
		lock.unlock();
		epoch.wait(__SPRT_TAU_TIMEOUT_INFINITE);
	}
}

ssize_t pipeWrite(__fd_slot *slot, const void *buffer, size_t size, off64_t *offset, uint32_t) {
	if (offset) {
		return __tau_ret(-ESPIPE);
	}
	auto &pipe = *static_cast<LocalPipe *>(slot->handle);
	size_t done = 0;
	while (done < size) {
		const ReadinessEpoch epoch;
		unique_lock lock(pipe.lock);
		const auto room = LocalPipe::Capacity - pipe.used;
		const bool nonblocking = slot->flags & __SPRT_O_NONBLOCK;
		if (!pipe.reader) {
			return done ? ssize_t(done) : __tau_ret(-EPIPE);
		}
		// A write up to PIPE_BUF is either copied in one operation or waits for room.
		if (room && (size > LocalPipe::Capacity || room >= size)) {
			const auto count = min(size - done, room);
			const auto tail = (pipe.head + pipe.used) % LocalPipe::Capacity;
			const auto first = min(count, LocalPipe::Capacity - tail);
			auto bytes = static_cast<const char *>(buffer) + done;
			memcpy(pipe.buffer + tail, bytes, first);
			memcpy(pipe.buffer, bytes + first, count - first);
			pipe.used += count;
			done += count;
			lock.unlock();
			notifyPipeProgress();
			if (nonblocking) {
				break;
			}
		} else {
			if (nonblocking) {
				return __tau_ret(-EAGAIN);
			}
			lock.unlock();
			epoch.wait(__SPRT_TAU_TIMEOUT_INFINITE);
		}
	}
	return done;
}

bool isReader(const __fd_slot *slot) { return slot->ops->fo_read == &pipeRead; }

int pipeClose(__fd_slot *slot) {
	auto pipe = static_cast<LocalPipe *>(slot->handle);
	unique_lock lock(pipe->lock);
	(isReader(slot) ? pipe->reader : pipe->writer) = false;
	slot->handle = nullptr;
	const bool unused = !pipe->reader && !pipe->writer;
	lock.unlock();
	notifyPipeProgress();
	if (unused) {
		sprt::__delete(pipe);
	}
	return 0;
}

int pipeControl(__fd_slot *slot, int, int cmd, intptr_t value, __fd_ctl_mode how) {
	if (how != __fd_ctl_mode::fnctl) {
		return __tau_ret(-ENOTTY);
	}
	auto &pipe = *static_cast<LocalPipe *>(slot->handle);
	unique_lock lock(pipe.lock);
	switch (cmd) {
	case __SPRT_F_GETFD: return slot->flags & __SPRT_O_CLOEXEC ? __SPRT_FD_CLOEXEC : 0;
	case __SPRT_F_GETFL: return slot->flags & ~__SPRT_O_CLOEXEC;
	case __SPRT_F_SETFD:
		slot->flags = (slot->flags & ~__SPRT_O_CLOEXEC)
				| (value & __SPRT_FD_CLOEXEC ? __SPRT_O_CLOEXEC : 0);
		return 0;
	case __SPRT_F_SETFL:
		slot->flags = (slot->flags & ~__SPRT_O_NONBLOCK) | (value & __SPRT_O_NONBLOCK);
		return 0;
	default: return __tau_ret(-EINVAL);
	}
}

int pipeStat(__fd_slot *, struct __SPRT_STAT_NAME *info) {
	*info = {};
	info->st_mode = __SPRT_S_IFIFO | 0600;
	info->st_blksize = LocalPipe::Capacity;
	return 0;
}

constexpr __fd_ops PipeReadOps{
	.fo_read = &pipeRead,
	.fo_ioctl = &pipeControl,
	.fo_close = &pipeClose,
	.fo_stat = &pipeStat,
};
constexpr __fd_ops PipeWriteOps{
	.fo_write = &pipeWrite,
	.fo_ioctl = &pipeControl,
	.fo_close = &pipeClose,
	.fo_stat = &pipeStat,
};

short pipeReady(__fd_slot *slot, short events) {
	auto &pipe = *static_cast<LocalPipe *>(slot->handle);
	unique_lock lock(pipe.lock);
	if (isReader(slot)) {
		return (pipe.used ? events & __SPRT_POLLIN : 0) | (pipe.writer ? 0 : __SPRT_POLLHUP);
	}
	return !pipe.reader ? __SPRT_POLLERR
						: (pipe.used == 0 ? events & __SPRT_POLLOUT : 0);
}

} // namespace

static int __tau_poll(struct __SPRT_POLLFD_NAME *fds, __SPRT_ID(nfds_t) n, unsigned long long timeoutNs) {
	auto libc = __libc::get();
	unsigned long long deadline = timeoutNs == __SPRT_TAU_TIMEOUT_INFINITE ? 0 : __sprt_tau_clock_ns() + timeoutNs;
	for (;;) {
		const ReadinessEpoch epoch;
		int ready = 0;
		for (__SPRT_ID(nfds_t) i = 0; i < n; ++i) {
			fds[i].revents = 0;
			if (fds[i].fd < 0) {
				continue;
			}
			auto slot = libc->get_fd_slot(fds[i].fd);
			if (!slot || !slot->handle) {
				fds[i].revents = __SPRT_POLLNVAL;
			} else if (slot->ops == &PipeReadOps || slot->ops == &PipeWriteOps) {
				fds[i].revents = pipeReady(slot, fds[i].events);
			} else if (slot->ops == &libc->fdFileOps) {
				fds[i].revents = short(__sprt_tau_stream_ready(static_cast<__sprt_tau_stream *>(slot->handle),
						unsigned(fds[i].events) | __SPRT_TAU_POLLERR | __SPRT_TAU_POLLHUP));
			} else if (slot->ops == __tau_fs_ops()) {
				fds[i].revents = short(fds[i].events & (__SPRT_POLLIN | __SPRT_POLLOUT));
			} else if (slot->ops == __tau_sock_ops()) {
				fds[i].revents = short(__sprt_tau_sock_ready(*static_cast<__sprt_tau_sock **>(slot->handle),
						unsigned(fds[i].events) | __SPRT_TAU_POLLERR | __SPRT_TAU_POLLHUP));
			} else {
				int r = __tau_gpufd_ready(slot, fds[i].events);
				fds[i].revents = short(r < 0 ? 0 : r);
			}
			ready += fds[i].revents ? 1 : 0;
		}
		if (ready) {
			return ready;
		}
		unsigned long long now = __sprt_tau_clock_ns();
		if (timeoutNs == 0 || (deadline && now >= deadline)) {
			return 0;
		}
		epoch.wait(deadline ? deadline - now : __SPRT_TAU_TIMEOUT_INFINITE);
	}
}

} // namespace sprt

__SPRT_C_FUNC int poll(struct __SPRT_POLLFD_NAME *fds, __SPRT_ID(nfds_t) n, int timeout) __SPRT_NOEXCEPT {
	if (!fds && n) {
		__sprt_errno = EFAULT;
		return -1;
	}
	return sprt::__tau_poll(fds, n,
			timeout < 0 ? __SPRT_TAU_TIMEOUT_INFINITE : (unsigned long long)timeout * 1'000'000ull);
}

__SPRT_C_FUNC int ppoll(struct __SPRT_POLLFD_NAME *fds, __SPRT_ID(nfds_t) n, const struct __SPRT_TIMESPEC_NAME *ts,
		const __SPRT_ID(sigset_t) *) __SPRT_NOEXCEPT {
	if (!fds && n) {
		__sprt_errno = EFAULT;
		return -1;
	}
	return sprt::__tau_poll(fds, n,
			ts ? (unsigned long long)ts->tv_sec * 1'000'000'000ull + (unsigned long long)ts->tv_nsec
			   : __SPRT_TAU_TIMEOUT_INFINITE);
}

__SPRT_C_FUNC int pipe2(int fds[2], int flags) __SPRT_NOEXCEPT {
	using namespace sprt;
	if (!fds || (flags & ~(__SPRT_O_CLOEXEC | __SPRT_O_NONBLOCK))) {
		return __tau_ret(!fds ? -EFAULT : -EINVAL);
	}
	auto pipe = new (sprt::nothrow) LocalPipe;
	if (!pipe) {
		return __tau_ret(-ENOMEM);
	}
	auto libc = __libc::get();
	const auto readFd = libc->create_fd(pipe, &PipeReadOps, flags | __SPRT_O_RDONLY, 0);
	if (readFd < 0) {
		sprt::__delete(pipe);
		return -1;
	}
	const auto writeFd = libc->create_fd(pipe, &PipeWriteOps, flags | __SPRT_O_WRONLY, 0);
	if (writeFd < 0) {
		auto error = __sprt_errno;
		auto slot = libc->get_fd_slot(readFd);
		slot->handle = nullptr;
		libc->release_fd(readFd);
		sprt::__delete(pipe);
		__sprt_errno = error;
		return -1;
	}
	fds[0] = readFd;
	fds[1] = writeFd;
	return 0;
}

__SPRT_C_FUNC int pipe(int fds[2]) __SPRT_NOEXCEPT { return pipe2(fds, 0); }
