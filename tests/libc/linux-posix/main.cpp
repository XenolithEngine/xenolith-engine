// SPDX-License-Identifier: MIT
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <pwd.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/vfs.h>
#include <termios.h>
#if defined(__SPRT_LINUX_X86_64_GNU)
#include <sys/ucontext.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#if defined(__SPRT_LINUX_X86_64_GNU)
static volatile sig_atomic_t delivered;
static void onSignal(int sig, siginfo_t *info, void *context) {
	auto *frame = static_cast<ucontext_t *>(context);
	delivered = sig == SIGUSR1 && info->si_signo == sig && frame->uc_mcontext.gregs[REG_RIP] != 0;
}
#endif

int main() {
#if defined(__SPRT_LINUX_X86_64_GNU)
	struct sigaction action{}, previous{};
	action.sa_flags = SA_SIGINFO;
	action.sa_sigaction = onSignal;
	if (sigemptyset(&action.sa_mask) || sigaction(SIGUSR1, &action, &previous) || raise(SIGUSR1)
			|| !delivered || sigaction(SIGUSR1, &previous, nullptr)) {
		return 8;
	}
	struct termios settings;
	if (tcgetattr(-1, &settings) != -1 || errno != EBADF) {
		return 9;
	}
#endif
	auto *account = getpwuid(getuid());
	if (!account || account->pw_uid != getuid() || !account->pw_dir || !account->pw_name) {
		return 1;
	}
	endpwent();

	struct addrinfo hints{};
	hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo *addresses;
	if (getaddrinfo("127.0.0.1", "443", &hints, &addresses)) {
		return 6;
	}
	bool resolved = addresses && addresses->ai_addr && addresses->ai_addr->sa_family == AF_INET;
	freeaddrinfo(addresses);
	if (!resolved) {
		return 7;
	}

	struct statfs fs;
	struct rlimit limit;
	if (statfs(".", &fs) || !fs.f_bsize || getrlimit(RLIMIT_NOFILE, &limit)
			|| limit.rlim_cur > limit.rlim_max) {
		return 2;
	}

	posix_spawn_file_actions_t actions;
	if (posix_spawn_file_actions_init(&actions)) {
		return 3;
	}
	int result = posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
	char shell[] = "/bin/sh";
	char option[] = "-c";
	char script[] = "test -c /proc/self/fd/0 && exit 42";
	char *args[] = {shell, option, script, nullptr};
	char *env[] = {nullptr};
	pid_t child;
	if (!result) {
		result = posix_spawn(&child, shell, &actions, nullptr, args, env);
	}
	posix_spawn_file_actions_destroy(&actions);
	if (result) {
		return 4;
	}
	int status;
	pid_t waited;
	do { waited = waitpid(child, &status, 0); } while (waited == -1 && errno == EINTR);
	return waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 42 && !WIFSIGNALED(status)
			? 0
			: 5;
}
