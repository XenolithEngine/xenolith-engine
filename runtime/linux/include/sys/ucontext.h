// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/ucontext.h>
#elif defined(__SPRT_LINUX_X86_64_GNU)
#include <signal.h>

// The x86-64 GNU libc signal frame contains 23 general registers in kernel order.
typedef long long greg_t;
typedef greg_t gregset_t[23];
#define REG_RBP 10
#define REG_RSP 15
#define REG_RIP 16
typedef struct {
	gregset_t gregs;
	void *fpregs;
	unsigned long long __reserved[8];
} mcontext_t;

typedef struct ucontext_t {
	unsigned long uc_flags;
	struct ucontext_t *uc_link;
	stack_t uc_stack;
	mcontext_t uc_mcontext;
	sigset_t uc_sigmask;
	unsigned long long __fpregs_mem[64];
	unsigned long long __ssp[4];
} ucontext_t;
#endif
