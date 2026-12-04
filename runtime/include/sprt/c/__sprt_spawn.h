// SPDX-License-Identifier: MIT
#pragma once

#include <sprt/c/__sprt_signal.h>
#include <sprt/gen/c/cross/__sprt_fstypes.h>

typedef struct {
	void *native;
} __sprt_posix_spawn_file_actions_t;
typedef struct {
	void *native;
} __sprt_posix_spawnattr_t;

__SPRT_BEGIN_DECL

SPRT_API int __sprt_posix_spawn_file_actions_init(__sprt_posix_spawn_file_actions_t *actions);
SPRT_API int __sprt_posix_spawn_file_actions_destroy(__sprt_posix_spawn_file_actions_t *actions);
SPRT_API int __sprt_posix_spawn_file_actions_addclose(__sprt_posix_spawn_file_actions_t *actions,
		int fd);
SPRT_API int __sprt_posix_spawn_file_actions_adddup2(__sprt_posix_spawn_file_actions_t *actions,
		int fd, int target);
SPRT_API int __sprt_posix_spawn_file_actions_addopen(__sprt_posix_spawn_file_actions_t *actions,
		int fd, const char *path, int flags, __sprt_mode_t mode);
SPRT_API int __sprt_posix_spawnattr_init(__sprt_posix_spawnattr_t *attr);
SPRT_API int __sprt_posix_spawnattr_destroy(__sprt_posix_spawnattr_t *attr);
SPRT_API int __sprt_posix_spawnattr_setflags(__sprt_posix_spawnattr_t *attr, short flags);
SPRT_API int __sprt_posix_spawnattr_setsigmask(__sprt_posix_spawnattr_t *attr,
		const __sprt_sigset_t *mask);
SPRT_API int __sprt_posix_spawnattr_setsigdefault(__sprt_posix_spawnattr_t *attr,
		const __sprt_sigset_t *mask);
SPRT_API int __sprt_posix_spawn(__sprt_pid_t *pid, const char *path,
		const __sprt_posix_spawn_file_actions_t *actions, const __sprt_posix_spawnattr_t *attr,
		char *const argv[], char *const envp[]);
SPRT_API int __sprt_posix_spawnp(__sprt_pid_t *pid, const char *path,
		const __sprt_posix_spawn_file_actions_t *actions, const __sprt_posix_spawnattr_t *attr,
		char *const argv[], char *const envp[]);

__SPRT_END_DECL
