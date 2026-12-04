// SPDX-License-Identifier: MIT
#define __SPRT_BUILD 1
#define _LARGEFILE64_SOURCE 1
#include <sprt/gen/c/bits/__sprt_targets.h>

#if SPRT_LINUX
#include <sprt/c/sys/__sprt_statfs.h>
#include <string.h>
#include <sys/vfs.h>

static void copyStatfs(__sprt_statfs_record *out, const struct statfs64 &native) {
	out->f_type = native.f_type;
	out->f_bsize = native.f_bsize;
	out->f_blocks = native.f_blocks;
	out->f_bfree = native.f_bfree;
	out->f_bavail = native.f_bavail;
	out->f_files = native.f_files;
	out->f_ffree = native.f_ffree;
	static_assert(sizeof(out->f_fsid) == sizeof(native.f_fsid));
	memcpy(&out->f_fsid, &native.f_fsid, sizeof(out->f_fsid));
	out->f_namelen = native.f_namelen;
	out->f_frsize = native.f_frsize;
	out->f_flags = native.f_flags;
}

extern "C" int __sprt_statfs(const char *path, __sprt_statfs_record *out) {
	struct statfs64 native;
	int result = ::statfs64(path, &native);
	if (!result) {
		copyStatfs(out, native);
	}
	return result;
}

extern "C" int __sprt_fstatfs(int fd, __sprt_statfs_record *out) {
	struct statfs64 native;
	int result = ::fstatfs64(fd, &native);
	if (!result) {
		copyStatfs(out, native);
	}
	return result;
}
#endif
