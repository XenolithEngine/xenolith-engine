// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/auxv.h>
#else
#include <sprt/c/bits/__sprt_def.h>
__SPRT_BEGIN_DECL
#include <elf.h>
unsigned long getauxval(unsigned long type);
__SPRT_END_DECL
#endif
