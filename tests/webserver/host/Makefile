# Copyright (c) 2026 Xenolith Team <admin@xenolith.studio>
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in
# all copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
# THE SOFTWARE.

LOCAL_MAKEFILE := $(lastword $(MAKEFILE_LIST))
STAPPLER_BUILD_ROOT ?= $(dir $(LOCAL_MAKEFILE))../../../make
LOCAL_OUTDIR := $(dir $(LOCAL_MAKEFILE))stappler-build
ifeq ($(ASAN),1)
LOCAL_OUTDIR := $(LOCAL_OUTDIR)/asan
endif
ifeq ($(WS_TSAN),1)
LOCAL_OUTDIR := $(LOCAL_OUTDIR)/tsan
TSAN := 1
endif
LOCAL_EXECUTABLE := webserver-host
LOCAL_PRIVATE_INCLUDE_PCH := SPCommon.h
LOCAL_MODULES_PATHS := stappler/stappler-modules.mk
LOCAL_MODULES := stappler_webserver stappler_data stappler_filesystem
LOCAL_MAIN := main.cpp
LOCAL_MACOS_BUNDLE := 0
include $(STAPPLER_BUILD_ROOT)/universal.mk
