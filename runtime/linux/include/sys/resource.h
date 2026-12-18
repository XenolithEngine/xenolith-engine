// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/resource.h>
#else
#include <stdint.h>

typedef uint64_t rlim_t;
struct rlimit {
	rlim_t rlim_cur;
	rlim_t rlim_max;
};

#define RLIMIT_STACK 3
#define RLIMIT_CORE 4
#define RLIMIT_NOFILE 7
#define RLIM_INFINITY UINT64_MAX

__SPRT_BEGIN_DECL
SPRT_API int __sprt_getrlimit(int, uint64_t *, uint64_t *);
SPRT_API int __sprt_setrlimit(int, uint64_t, uint64_t);
SPRT_FORCEINLINE int getrlimit(int resource, struct rlimit *limits) {
	return __sprt_getrlimit(resource, &limits->rlim_cur, &limits->rlim_max);
}
SPRT_FORCEINLINE int setrlimit(int resource, const struct rlimit *limits) {
	return __sprt_setrlimit(resource, limits->rlim_cur, limits->rlim_max);
}
__SPRT_END_DECL
#endif
