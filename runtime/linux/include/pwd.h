// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <pwd.h>
#else
#include <sys/types.h>
#include <sprt/c/__sprt_pwd.h>

__SPRT_BEGIN_DECL

SPRT_FORCEINLINE struct passwd *getpwuid(uid_t uid) { return __sprt_getpwuid(uid); }
SPRT_FORCEINLINE void endpwent(void) { __sprt_endpwent(); }

__SPRT_END_DECL
#endif
