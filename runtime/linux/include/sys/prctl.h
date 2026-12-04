// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/prctl.h>
#else
#include <sprt/c/bits/__sprt_def.h>

#define PR_SET_PDEATHSIG 1
__SPRT_BEGIN_DECL
int prctl(int operation, ...);
__SPRT_END_DECL
#endif
