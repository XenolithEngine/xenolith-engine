// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/wait.h>
#else
#include <sys/types.h>
#include <sprt/c/__sprt_stdlib.h>

#define WNOHANG 1
#define WUNTRACED 2
#define WCONTINUED 8
#define WIFEXITED(s) __SPRT_WIFEXITED(s)
#define WEXITSTATUS(s) __SPRT_WEXITSTATUS(s)
#define WIFSIGNALED(s) __SPRT_WIFSIGNALED(s)
#define WTERMSIG(s) __SPRT_WTERMSIG(s)
#define WIFSTOPPED(s) __SPRT_WIFSTOPPED(s)
#define WSTOPSIG(s) __SPRT_WSTOPSIG(s)
#define WIFCONTINUED(s) ((s) == 0xffff)
#define WCOREDUMP(s) ((s) & 0x80)

__SPRT_BEGIN_DECL
SPRT_API pid_t __sprt_waitpid(pid_t, int *, int);
SPRT_FORCEINLINE pid_t waitpid(pid_t child, int *status, int options) {
	return __sprt_waitpid(child, status, options);
}
__SPRT_END_DECL
#endif
