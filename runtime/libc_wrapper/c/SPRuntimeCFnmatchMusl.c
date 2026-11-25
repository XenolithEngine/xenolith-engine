/**
Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
**/

#define __SPRT_BUILD 1
#include <sprt/c/bits/__sprt_def.h>
#if SPRT_EMBOX_UPSTREAM
#include <sprt/c/__sprt_fnmatch.h>
#define POSIX_FNMATCH_H_
#define FNM_PATHNAME __SPRT_FNM_PATHNAME
#define FNM_NOESCAPE __SPRT_FNM_NOESCAPE
#define FNM_PERIOD __SPRT_FNM_PERIOD
#define FNM_LEADING_DIR __SPRT_FNM_LEADING_DIR
#define FNM_CASEFOLD __SPRT_FNM_CASEFOLD
#define FNM_NOMATCH __SPRT_FNM_NOMATCH
#define fnmatch __sprt_musl_fnmatch
#include "../../musl-libc/src/regex/fnmatch.c"
#endif
