// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <execinfo.h>
#else
#include <sprt/c/bits/__sprt_def.h>
__SPRT_BEGIN_DECL
int backtrace(void **buffer, int count);
char **backtrace_symbols(void *const *buffer, int count);
__SPRT_END_DECL
#endif
