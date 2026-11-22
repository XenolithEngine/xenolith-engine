# Copyright (c) 2026 Stappler Team <admin@stappler.org>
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
LOCAL_ROOT := $(dir $(LOCAL_MAKEFILE))
LOCAL_LIBRARY := uigen-tau-check
LOCAL_BUILD_SHARED := 0
LOCAL_BUILD_STATIC := 1
LOCAL_CXXFLAGS := -D__SPRT_USE_STL=0
LOCAL_MODULES_PATHS := stappler/stappler-modules.mk xenolith/xenolith-modules.mk
LOCAL_MODULES := xenolith_renderer_ui runtime_shared
LOCAL_UI_PROJECT := ../../../utils/xluigen/fixtures/controls/project.json
LOCAL_UI_UNIT := controls
APPCONFIG_APP_NAME := UiGen
APPCONFIG_BUNDLE_NAME := org.stappler.UiGen
APPCONFIG_APP_PATH_COMMON := 0
include $(STAPPLER_BUILD_ROOT)/universal.mk
