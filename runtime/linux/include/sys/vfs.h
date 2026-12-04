// SPDX-License-Identifier: MIT
#pragma once

#if defined(__SPRT_BUILD) && __STDC_HOSTED__ == 1
#include_next <sys/vfs.h>
#else
#include <sprt/c/sys/__sprt_statfs.h>

__SPRT_BEGIN_DECL
SPRT_FORCEINLINE int statfs(const char *path, struct statfs *out) {
	return __sprt_statfs(path, out);
}
SPRT_FORCEINLINE int fstatfs(int fd, struct statfs *out) { return __sprt_fstatfs(fd, out); }
__SPRT_END_DECL
#endif
