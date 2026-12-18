// SPDX-License-Identifier: MIT
#pragma once

#include <sprt/gen/c/bits/__sprt_int64_t.h>
#include <sprt/gen/c/bits/__sprt_uint64_t.h>

#ifdef __SPRT_BUILD
#define __SPRT_STATFS_NAME __sprt_statfs_record
#else
#define __SPRT_STATFS_NAME statfs
#endif

__SPRT_BEGIN_DECL
struct __SPRT_STATFS_NAME {
	__sprt_int64_t f_type;
	__sprt_int64_t f_bsize;
	__sprt_uint64_t f_blocks;
	__sprt_uint64_t f_bfree;
	__sprt_uint64_t f_bavail;
	__sprt_uint64_t f_files;
	__sprt_uint64_t f_ffree;
	struct {
		int __val[2];
	} f_fsid;
	__sprt_int64_t f_namelen;
	__sprt_int64_t f_frsize;
	__sprt_int64_t f_flags;
};
SPRT_API int __sprt_statfs(const char *, struct __SPRT_STATFS_NAME *);
SPRT_API int __sprt_fstatfs(int, struct __SPRT_STATFS_NAME *);
__SPRT_END_DECL
