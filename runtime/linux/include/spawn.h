// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <spawn.h>
#else
#include <signal.h>
#include <sys/types.h>
#include <sprt/c/__sprt_spawn.h>

typedef __sprt_posix_spawn_file_actions_t posix_spawn_file_actions_t;
typedef __sprt_posix_spawnattr_t posix_spawnattr_t;

#define POSIX_SPAWN_SETPGROUP 2
#define POSIX_SPAWN_SETSIGDEF 4
#define POSIX_SPAWN_SETSIGMASK 8

__SPRT_BEGIN_DECL

SPRT_FORCEINLINE int posix_spawn_file_actions_init(posix_spawn_file_actions_t *actions) {
	return __sprt_posix_spawn_file_actions_init(actions);
}

SPRT_FORCEINLINE int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *actions) {
	return __sprt_posix_spawn_file_actions_destroy(actions);
}

SPRT_FORCEINLINE int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *actions,
		int fd) {
	return __sprt_posix_spawn_file_actions_addclose(actions, fd);
}

SPRT_FORCEINLINE int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *actions, int fd,
		int target) {
	return __sprt_posix_spawn_file_actions_adddup2(actions, fd, target);
}

SPRT_FORCEINLINE int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *actions, int fd,
		const char *path, int flags, mode_t mode) {
	return __sprt_posix_spawn_file_actions_addopen(actions, fd, path, flags, mode);
}

SPRT_FORCEINLINE int posix_spawnattr_init(posix_spawnattr_t *attr) {
	return __sprt_posix_spawnattr_init(attr);
}

SPRT_FORCEINLINE int posix_spawnattr_destroy(posix_spawnattr_t *attr) {
	return __sprt_posix_spawnattr_destroy(attr);
}

SPRT_FORCEINLINE int posix_spawnattr_setflags(posix_spawnattr_t *attr, short flags) {
	return __sprt_posix_spawnattr_setflags(attr, flags);
}

SPRT_FORCEINLINE int posix_spawnattr_setsigmask(posix_spawnattr_t *attr, const sigset_t *mask) {
	return __sprt_posix_spawnattr_setsigmask(attr, mask);
}

SPRT_FORCEINLINE int posix_spawnattr_setsigdefault(posix_spawnattr_t *attr, const sigset_t *mask) {
	return __sprt_posix_spawnattr_setsigdefault(attr, mask);
}

SPRT_FORCEINLINE int posix_spawn(pid_t *pid, const char *path,
		const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr,
		char *const argv[], char *const envp[]) {
	return __sprt_posix_spawn(pid, path, actions, attr, argv, envp);
}

SPRT_FORCEINLINE int posix_spawnp(pid_t *pid, const char *path,
		const posix_spawn_file_actions_t *actions, const posix_spawnattr_t *attr,
		char *const argv[], char *const envp[]) {
	return __sprt_posix_spawnp(pid, path, actions, attr, argv, envp);
}

__SPRT_END_DECL
#endif
