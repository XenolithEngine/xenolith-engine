// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/inotify.h>
#else
#include "../../../musl-libc/include/sys/inotify.h"
#endif
