// SPDX-License-Identifier: MIT
#define __SPRT_BUILD 1
#define _LARGEFILE64_SOURCE 1
#include <sprt/gen/c/bits/__sprt_targets.h>

#if SPRT_LINUX
#include <sprt/c/__sprt_spawn.h>
#include <spawn.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static_assert(
		POSIX_SPAWN_SETPGROUP == 2 && POSIX_SPAWN_SETSIGDEF == 4 && POSIX_SPAWN_SETSIGMASK == 8);
static_assert(sizeof(sigset_t) == sizeof(__sprt_sigset_t));

__SPRT_C_FUNC int __sprt_posix_spawn_file_actions_init(__sprt_posix_spawn_file_actions_t *actions) {
	auto *native =
			static_cast<posix_spawn_file_actions_t *>(malloc(sizeof(posix_spawn_file_actions_t)));
	if (!native) {
		return ENOMEM;
	}
	int error = ::posix_spawn_file_actions_init(native);
	if (error) {
		free(native);
		return error;
	}
	actions->native = native;
	return 0;
}

__SPRT_C_FUNC int __sprt_posix_spawn_file_actions_destroy(
		__sprt_posix_spawn_file_actions_t *actions) {
	auto *native = static_cast<posix_spawn_file_actions_t *>(actions->native);
	int error = ::posix_spawn_file_actions_destroy(native);
	if (!error) {
		free(native);
		actions->native = nullptr;
	}
	return error;
}

__SPRT_C_FUNC int __sprt_posix_spawn_file_actions_addclose(
		__sprt_posix_spawn_file_actions_t *actions, int fd) {
	auto *native = static_cast<posix_spawn_file_actions_t *>(actions->native);
	return ::posix_spawn_file_actions_addclose(native, fd);
}

__SPRT_C_FUNC int __sprt_posix_spawn_file_actions_adddup2(
		__sprt_posix_spawn_file_actions_t *actions, int fd, int target) {
	auto *native = static_cast<posix_spawn_file_actions_t *>(actions->native);
	return ::posix_spawn_file_actions_adddup2(native, fd, target);
}

__SPRT_C_FUNC int __sprt_posix_spawn_file_actions_addopen(
		__sprt_posix_spawn_file_actions_t *actions, int fd, const char *path, int flags,
		__sprt_mode_t mode) {
	auto *native = static_cast<posix_spawn_file_actions_t *>(actions->native);
	return ::posix_spawn_file_actions_addopen(native, fd, path, flags, mode);
}

__SPRT_C_FUNC int __sprt_posix_spawnattr_init(__sprt_posix_spawnattr_t *attr) {
	auto *native = static_cast<posix_spawnattr_t *>(malloc(sizeof(posix_spawnattr_t)));
	if (!native) {
		return ENOMEM;
	}
	int error = ::posix_spawnattr_init(native);
	if (error) {
		free(native);
		return error;
	}
	attr->native = native;
	return 0;
}

__SPRT_C_FUNC int __sprt_posix_spawnattr_destroy(__sprt_posix_spawnattr_t *attr) {
	auto *native = static_cast<posix_spawnattr_t *>(attr->native);
	int error = ::posix_spawnattr_destroy(native);
	if (!error) {
		free(native);
		attr->native = nullptr;
	}
	return error;
}

__SPRT_C_FUNC int __sprt_posix_spawnattr_setflags(__sprt_posix_spawnattr_t *attr, short flags) {
	auto *native = static_cast<posix_spawnattr_t *>(attr->native);
	return ::posix_spawnattr_setflags(native, flags);
}

__SPRT_C_FUNC int __sprt_posix_spawnattr_setsigmask(__sprt_posix_spawnattr_t *attr,
		const __sprt_sigset_t *mask) {
	auto *native = static_cast<posix_spawnattr_t *>(attr->native);
	sigset_t signals;
	memcpy(&signals, mask, sizeof(signals));
	return ::posix_spawnattr_setsigmask(native, &signals);
}

__SPRT_C_FUNC int __sprt_posix_spawnattr_setsigdefault(__sprt_posix_spawnattr_t *attr,
		const __sprt_sigset_t *mask) {
	auto *native = static_cast<posix_spawnattr_t *>(attr->native);
	sigset_t signals;
	memcpy(&signals, mask, sizeof(signals));
	return ::posix_spawnattr_setsigdefault(native, &signals);
}

__SPRT_C_FUNC int __sprt_posix_spawn(__sprt_pid_t *pid, const char *path,
		const __sprt_posix_spawn_file_actions_t *actions, const __sprt_posix_spawnattr_t *attr,
		char *const argv[], char *const envp[]) {
	return ::posix_spawn(pid, path,
			actions ? static_cast<posix_spawn_file_actions_t *>(actions->native) : nullptr,
			attr ? static_cast<posix_spawnattr_t *>(attr->native) : nullptr, argv, envp);
}

__SPRT_C_FUNC int __sprt_posix_spawnp(__sprt_pid_t *pid, const char *path,
		const __sprt_posix_spawn_file_actions_t *actions, const __sprt_posix_spawnattr_t *attr,
		char *const argv[], char *const envp[]) {
	return ::posix_spawnp(pid, path,
			actions ? static_cast<posix_spawn_file_actions_t *>(actions->native) : nullptr,
			attr ? static_cast<posix_spawnattr_t *>(attr->native) : nullptr, argv, envp);
}

#endif

#if SPRT_LINUX
#include <sys/resource.h>
#include <sys/wait.h>
#include <stdint.h>

static_assert(RLIMIT_CORE == 4 && RLIMIT_NOFILE == 7);
static_assert(WNOHANG == 1 && WUNTRACED == 2 && WCONTINUED == 8);

extern "C" SPRT_API pid_t __sprt_waitpid(pid_t child, int *status, int options) {
	return ::waitpid(child, status, options);
}

extern "C" SPRT_API int __sprt_getrlimit(int resource, uint64_t *cur, uint64_t *max) {
	struct rlimit64 native;
	int result = ::getrlimit64(resource, &native);
	if (!result) {
		*cur = native.rlim_cur;
		*max = native.rlim_max;
	}
	return result;
}

extern "C" SPRT_API int __sprt_setrlimit(int resource, uint64_t cur, uint64_t max) {
	struct rlimit64 native{cur, max};
	return ::setrlimit64(resource, &native);
}
#endif
