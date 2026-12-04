// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/syscall.h>
#else
#include <sprt/gen/c/cross/__sprt_syscall.h>
#define SYS_gettid __SPRT_SYSCALL_gettid
#define SYS_tgkill __SPRT_SYSCALL_tgkill
#define SYS_getdents64 __SPRT_SYSCALL_getdents64
#define SYS_rt_sigaction __SPRT_SYSCALL_rt_sigaction
#define SYS_rt_sigprocmask __SPRT_SYSCALL_rt_sigprocmask
#ifdef __SPRT_SYSCALL_close_range
#define __NR_close_range __SPRT_SYSCALL_close_range
#endif
__SPRT_BEGIN_DECL
long syscall(long, ...);
__SPRT_END_DECL
#endif
