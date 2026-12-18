/**
Copyright (c) 2025 Stappler Team <admin@stappler.org>

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
**/

#ifndef CORE_RUNTIME_INCLUDE_LIBC_SIGNAL_H_
#define CORE_RUNTIME_INCLUDE_LIBC_SIGNAL_H_

/*
	Dispatch header for <signal.h>:
	- hosted SPRT build -> forwards to the system <signal.h> (#include_next)
	- otherwise         -> SPRT's own declarations (defined inline below)

	Public surface provided by the SPRT-own path (internal __sprt_* helpers excluded).
	A function tagged [gate: X] is declared only when __SPRT_CONFIG_HAVE_X is set for
	the target (or when __SPRT_CONFIG_DEFINE_UNAVAILABLE_FUNCTIONS forces all of them).

	Macros:
	  Signal numbers (each defined only where the platform provides it):
	    SIGHUP, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGIOT, SIGBUS, SIGFPE,
	    SIGKILL, SIGSEGV, SIGUSR/SIGUSR1/SIGUSR2, SIGPIPE, SIGALRM, SIGTERM,
	    SIGSTKFLT, SIGCHLD, SIGCONT, SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU, SIGURG,
	    SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF, SIGWINCH, SIGIO, SIGPOLL, SIGPWR,
	    SIGSYS, SIGUNUSED
	  sigprocmask modes: SIG_BLOCK, SIG_UNBLOCK, SIG_SETMASK
	  _NSIG - one past the highest signal number

	Types:
	  sighandler - signal-handler function-pointer type
	  sigset_t   - a set of signals

	ISO C functions:
	  signal - install a disposition (handler) for a signal
	  raise  - send a signal to the calling process

	POSIX process-signal functions:
	  kill   - send a signal to a process (or test for its existence with sig 0)

	POSIX signal-set functions:
	  sigemptyset  - clear all signals from a set
	  sigfillset   - add every signal to a set
	  sigaddset    - add one signal to a set
	  sigdelset    - remove one signal from a set
	  sigismember  - test whether a signal is in a set
	  sigisemptyset - test whether a set is empty (GNU)
	  sigorset     - store the union of two sets (GNU)
	  sigandset    - store the intersection of two sets (GNU)

	POSIX signal-mask functions  [gate: SIGNAL_SIGPROCMASK]:
	  sigprocmask  - examine and/or change the blocked-signal mask
	  sigsuspend   - replace the mask and suspend until a signal arrives
	  sigpending   - retrieve the set of pending blocked signals
*/

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1

#include_next <signal.h>

#else

#include <sprt/c/__sprt_signal.h>
#include <sprt/gen/c/bits/__sprt_size_t.h>

#ifdef __SPRT_SIGHUP
#define SIGHUP __SPRT_SIGHUP
#endif

#ifdef __SPRT_SIGINT
#define SIGINT __SPRT_SIGINT
#endif

#ifdef __SPRT_SIGQUIT
#define SIGQUIT __SPRT_SIGQUIT
#endif

#ifdef __SPRT_SIGILL
#define SIGILL __SPRT_SIGILL
#endif

#ifdef __SPRT_SIGTRAP
#define SIGTRAP __SPRT_SIGTRAP
#endif

#ifdef __SPRT_SIGABRT
#define SIGABRT __SPRT_SIGABRT
#endif

#ifdef __SPRT_SIGIOT
#define SIGIOT __SPRT_SIGIOT
#endif

#ifdef __SPRT_SIGBUS
#define SIGBUS __SPRT_SIGBUS
#endif

#ifdef __SPRT_SIGFPE
#define SIGFPE __SPRT_SIGFPE
#endif

#ifdef __SPRT_SIGKILL
#define SIGKILL __SPRT_SIGKILL
#endif

#ifdef __SPRT_SIGUSR
#define SIGUSR __SPRT_SIGUSR
#endif

#ifdef __SPRT_SIGSEGV
#define SIGSEGV __SPRT_SIGSEGV
#endif

#ifdef __SPRT_SIGUSR
#define SIGUSR __SPRT_SIGUSR
#endif

#ifdef __SPRT_SIGUSR1
#define SIGUSR1 __SPRT_SIGUSR1
#endif

#ifdef __SPRT_SIGUSR2
#define SIGUSR2 __SPRT_SIGUSR2
#endif

#ifdef __SPRT_SIGPIPE
#define SIGPIPE __SPRT_SIGPIPE
#endif

#ifdef __SPRT_SIGALRM
#define SIGALRM __SPRT_SIGALRM
#endif

#ifdef __SPRT_SIGTERM
#define SIGTERM __SPRT_SIGTERM
#endif

#ifdef __SPRT_SIGSTKFLT
#define SIGSTKFLT __SPRT_SIGSTKFLT
#endif

#ifdef __SPRT_SIGCHLD
#define SIGCHLD __SPRT_SIGCHLD
#endif

#ifdef __SPRT_SIGCONT
#define SIGCONT __SPRT_SIGCONT
#endif

#ifdef __SPRT_SIGSTOP
#define SIGSTOP __SPRT_SIGSTOP
#endif

#ifdef __SPRT_SIGTSTP
#define SIGTSTP __SPRT_SIGTSTP
#endif

#ifdef __SPRT_SIGTTIN
#define SIGTTIN __SPRT_SIGTTIN
#endif

#ifdef __SPRT_SIGTTOU
#define SIGTTOU __SPRT_SIGTTOU
#endif

#ifdef __SPRT_SIGURG
#define SIGURG __SPRT_SIGURG
#endif

#ifdef __SPRT_SIGXCPU
#define SIGXCPU __SPRT_SIGXCPU
#endif

#ifdef __SPRT_SIGXFSZ
#define SIGXFSZ __SPRT_SIGXFSZ
#endif

#ifdef __SPRT_SIGVTALRM
#define SIGVTALRM __SPRT_SIGVTALRM
#endif

#ifdef __SPRT_SIGPROF
#define SIGPROF __SPRT_SIGPROF
#endif

#ifdef __SPRT_SIGWINCH
#define SIGWINCH __SPRT_SIGWINCH
#endif

#ifdef __SPRT_SIGIO
#define SIGIO __SPRT_SIGIO
#endif

#ifdef __SPRT_SIGPOLL
#define SIGPOLL __SPRT_SIGPOLL
#endif

#ifdef __SPRT_SIGPWR
#define SIGPWR __SPRT_SIGPWR
#endif

#ifdef __SPRT_SIGSYS
#define SIGSYS __SPRT_SIGSYS
#endif

#ifdef __SPRT_SIGUNUSED
#define SIGUNUSED __SPRT_SIGUNUSED
#endif


#define SIG_BLOCK __SPRT_SIG_BLOCK
#define SIG_UNBLOCK __SPRT_SIG_UNBLOCK
#define SIG_SETMASK __SPRT_SIG_SETMASK

#define _NSIG __SPRT__NSIG

// ISO C signal-disposition macros and the sig_atomic_t type.
#ifndef SIG_DFL
#define SIG_DFL __SPRT_SIG_DFL
#endif
#ifndef SIG_IGN
#define SIG_IGN __SPRT_SIG_IGN
#endif
#ifndef SIG_ERR
#define SIG_ERR __SPRT_SIG_ERR
#endif

typedef __SPRT_ID(sig_atomic_t) sig_atomic_t;

typedef __SPRT_ID(sighandler) sighandler;
#if SPRT_LINUX
#define NSIG _NSIG
typedef sighandler sighandler_t;
#endif

typedef __SPRT_ID(sigset_t) sigset_t;
#if defined(__SPRT_LINUX_X86_64_GNU)
typedef struct {
	int si_signo;
	int si_errno;
	int si_code;
	unsigned long __data[14];
} siginfo_t;
typedef struct {
	void *ss_sp;
	int ss_flags;
	__SPRT_ID(size_t) ss_size;
} stack_t;
#define SA_SIGINFO 4
#define SA_ONSTACK 0x08000000
struct sigaction {
	union {
		sighandler_t sa_handler;
		void (*sa_sigaction)(int, siginfo_t *, void *);
	};
	sigset_t sa_mask;
	int sa_flags;
	void (*sa_restorer)(void);
};
__SPRT_BEGIN_DECL
int sigaction(int, const struct sigaction *, struct sigaction *);
int sigaltstack(const stack_t *, stack_t *);
__SPRT_END_DECL
#endif

__SPRT_BEGIN_DECL

SPRT_UMBRELLA_FUNC
int sigemptyset(sigset_t *set) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigemptyset)(set);
}
#endif

SPRT_UMBRELLA_FUNC
int sigfillset(sigset_t *set) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigfillset)(set);
}
#endif

SPRT_UMBRELLA_FUNC
int sigaddset(sigset_t *set, int s) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigaddset)(set, s);
}
#endif

SPRT_UMBRELLA_FUNC
int sigdelset(sigset_t *set, int s) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigdelset)(set, s);
}
#endif

SPRT_UMBRELLA_FUNC
int sigismember(const sigset_t *set, int s) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigismember)(set, s);
}
#endif

#if __SPRT_CONFIG_HAVE_SIGNAL_SIGPROCMASK || __SPRT_CONFIG_DEFINE_UNAVAILABLE_FUNCTIONS

SPRT_UMBRELLA_FUNC
int sigprocmask(int mode, const sigset_t *__SPRT_RESTRICT a,
		sigset_t *__SPRT_RESTRICT b) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigprocmask)(mode, a, b);
}
#endif

SPRT_UMBRELLA_FUNC
int sigsuspend(const sigset_t *set) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigsuspend)(set);
}
#endif

SPRT_UMBRELLA_FUNC
int sigpending(sigset_t *set) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigpending)(set);
}
#endif

#endif // __SPRT_CONFIG_HAVE_SIGNAL_SIGPROCMASK

SPRT_UMBRELLA_FUNC
int sigisemptyset(const sigset_t *set) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigisemptyset)(set);
}
#endif

SPRT_UMBRELLA_FUNC
int sigorset(sigset_t *set, const sigset_t *a, const sigset_t *b) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigorset)(set, a, b);
}
#endif

SPRT_UMBRELLA_FUNC
int sigandset(sigset_t *set, const sigset_t *a, const sigset_t *b) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(sigandset)(set, a, b);
}
#endif

SPRT_UMBRELLA_FUNC
sighandler signal(int sig, sighandler act) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(signal)(sig, act);
}
#endif

SPRT_UMBRELLA_FUNC
int raise(int sig) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(raise)(sig);
}
#endif

SPRT_UMBRELLA_FUNC
int kill(__SPRT_ID(pid_t) pid, int sig) SPRT_UMBRELLA_END
#if SPRT_UMBRELLA_REQUIRED
{
	return __SPRT_ID(kill)(pid, sig);
}
#endif

__SPRT_END_DECL

#endif

#endif // CORE_RUNTIME_INCLUDE_LIBC_SIGNAL_H_
