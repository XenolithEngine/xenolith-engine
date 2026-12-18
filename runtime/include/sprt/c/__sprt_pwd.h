// SPDX-License-Identifier: MIT
#pragma once

#include <sprt/gen/c/cross/__sprt_sysid.h>

#ifdef __SPRT_BUILD
#define __SPRT_PASSWD_NAME __SPRT_ID(passwd)
#else
#define __SPRT_PASSWD_NAME passwd
#endif

__SPRT_BEGIN_DECL

struct __SPRT_PASSWD_NAME {
	char *pw_name;
	char *pw_passwd;
	__SPRT_ID(uid_t) pw_uid;
	__SPRT_ID(gid_t) pw_gid;
	char *pw_gecos;
	char *pw_dir;
	char *pw_shell;
};

SPRT_API struct __SPRT_PASSWD_NAME *__SPRT_ID(getpwuid)(__SPRT_ID(uid_t));
SPRT_API void __SPRT_ID(endpwent)(void);

__SPRT_END_DECL
